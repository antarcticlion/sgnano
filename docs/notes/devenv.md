# 開発環境（ビルド・書き込み・診断・静的解析・SRAM）

> docs/DEVELOPMENT.md から分けた**経緯と詳細**（2026-10-03）。いまの状態・決まりごと・手順は docs/DEVELOPMENT.md を見ること。
> 各節は日付つきの記録なので、古い記述を新しい節が訂正していることがある（訂正には【訂正】【追記】の注記を付けた）。

## 診断ビルド（切り分け用）
`cmake -DSGNANO_DIAG_NO_VGA=ON`（VGAなし・LED(GP25)点滅+USB-CDCログ）、`-DSGNANO_DIAG_NO_OVERCLOCK=ON`（クロック無変更）、
`-DSGNANO_DIAG_PSRAM=ON`（PSRAM の分周x RXDELAY 掃引・自己検証・帯域測定）、`-DSGNANO_CORE_VOLTAGE=VREG_VOLTAGE_1_20`、`-DSGNANO_FLASH_CLKDIV=<n>` / `-DSGNANO_FLASH_RXDELAY=<n>`（boot2 上書き）、
`-DSGNANO_WATCHDOG_MS=<ms>`（既定500、0で無効）、`-DSGNANO_USB_DEBUG=1|2`（既定1）、
`-DSGNANO_USB_LOG_RAM=ON`（TinyUSB のログを RAM に貯める。`u` キーで吐き出し）。
（CPU描画の負荷テスト `drawtest` は凍結時に削除した。コミット 0fb5501 に残っている。）
別ディレクトリ（`build_*`）で構成すること。picotool の再ビルドを避けるには `-Dpicotool_DIR=$PWD/build/_deps/picotool` を付ける。

## ビルド・書き込み
- `scripts/build.sh [clean]` → `build/sgnano.uf2` / `build/sgnano.elf`（初回は SDK が picotool をビルドするため数分かかる）
- ボードヘッダは `boards/sgnano_rp2350b.h`（SDK の WeAct RP2350B ヘッダの複製。フラッシュ分周を3に変更、UART/I2C/SPI既定ピンを削除）
- **書き込みも実機の操作も、この環境から直接できる**（2026-09-24 から）。ユーザーの手作業は不要。
  - `scripts/flash_swd.sh` で書き込み（OpenOCD + デバッグプローブ、SWD）
  - `scripts/console.sh` でログの読み取りとキー入力（プローブの UART ブリッジ `/dev/ttyACM0`）
  - **実機確認のたびにユーザーへログを頼む必要はない。自分で書き込んで測ること。**
  - 前提: Windows 側で `usbipd attach --busid <B> --wsl` してプローブを渡してあること。
    渡されていなければ `lsusb` に `2e8a:000c Raspberry Pi Debugprobe` が出ないので、ユーザーに依頼する。
- 書き込みの詳細（`scripts/flash_swd.sh`）:
  - **大きな像（ABI 5.0 は約 3.5MB）は `scripts/flash_chunks.sh build/sgnano.elf` が確実**。
    2026-11-11 は `ADAPTER_SPEED=500 RETRIES=8` で通した（1〜2 チャンクの再試行は正常）。
    `ADAPTER_SPEED=100` は 20 分以上かかるので使わない。
  - `scripts/flash_swd.sh` で `build/sgnano.elf` を書き込んでリセット。
    `--attach` で接続したまま（gdb 用、:3333）、`--reset` でリセットのみ。
  - OpenOCD は **RP2350 対応の Raspberry Pi 版**が要る（`tcl/target/rp2350.cfg` を持つもの）。
    既定の場所は `~/Project/openocd/src/openocd` と `~/Project/openocd/tcl`。
    環境変数 `OPENOCD` / `OPENOCD_SCRIPTS` で変えられる。
    （ディストリの openocd 0.11.0 は RP2350 に対応していない。）
  - WSL では Windows 側から PicoProbe を渡す: `usbipd list` → `usbipd bind --busid <B>`（初回のみ）
    → `usbipd attach --busid <B> --wsl`
- 従来の方法も残してある（`scripts/flash.sh`）。プローブが使えないときの予備。
  - (a) BOOTSEL で出た Windows ドライブへ UF2 をコピー（`scripts/flash.sh /mnt/<drive>`）
  - (b) usbipd-win + `picotool load -f build/sgnano.elf`
- **フォント ROM（フラッシュ末尾4MB）は SWD の書き込みでは消えない**（ELF のセクションだけを書くため）。
  `EmbFont16Uni.uf2` を入れ直す必要があるのは、フラッシュ全体を消したときだけ。
- OpenOCD が読み取った実機の素性: **RP2350 rev 2**、フラッシュ **W25Q128FV/JV（id 0x1840ef、16MB）**。

### 【重要】デバッグ中に QSPI が壊れることがある → レスキューリセットで戻す
**症状**: `reset run` してもプログラムが動かない。UART に何も出ない。OpenOCD が
`QSPI Flash id = 0xb8ffef not recognised`（毎回違う値）と言う。halt すると
`pc = 0xEFFFFFFE`（Cortex-M のロックアップ）や ブートROM 内（0x0000xxxx）にいる。
- **原因**: PSRAM を QPI モードで使っている最中に `halt` やリセットが入ると、QSPI バスが
  中途半端な状態で止まり、ブートROM がフラッシュを読めなくなる。
- **対処**: `openocd -f interface/cmsis-dap.cfg -f target/rp2350-rescue.cfg -c init -c exit`
  （レスキューリセット）。これでフラッシュIDが正しく読めるようになる。そのあと普通に書き込める。
  電源の入れ直しでも直る。
- **教訓（2026-09-24 にやらかした）**: この状態を「USB ホストのコードがロックアップさせた」と
  誤診し、無関係な場所を調べた。**`halt` したあとに様子がおかしくなったら、まずレスキューリセット**して
  素の状態に戻してから切り分けること。動作中の観察は `halt` ではなく
  UART のログや `mdw`（実行したままメモリを読む）で行うほうが安全。


### 【重要】QSPI が中途半端な状態で止まる件（再掲・頻発する）
`halt` したあとや `reset run` を繰り返したあと、ブートROM がフラッシュを読めなくなり、
`PC=0x0000655c`（ブートROM 内）から進まなくなることがよくある。`vga_frame_count` を読むと
0 のまま、あるいは SRAM がゴミのまま。
- **対処**: `scripts/flash_swd.sh --rescue`（`target/rp2350-rescue.cfg`）。そのあと普通に書き込める。
- **測定の前には毎回 `--rescue` してから書き込む**こと。そうしないと「動かない」のが
  QSPI のせいなのか調べている対象のせいなのか分からなくなる（実際それで何度も混乱した）。


## SRAM を空ける試行: FB なしビルドの XIP 実行（T7・2026-10-02）
`-DSGNANO_PSRAM_FB=OFF -DSGNANO_XIP=ON` で、プログラム全体を SRAM へ写す（`copy_to_ram`）のをやめ、
**フラッシュから直接実行**する。熱い経路（`__not_in_flash_func` の34関数：ライン割り込み・描画・ローレゾ・テキスト合成）だけが SRAM に残る。
```
cmake -B build_xip -G Ninja -DSGNANO_PSRAM_FB=OFF -DSGNANO_XIP=ON -Dpicotool_DIR=$PWD/build/_deps/picotool
ninja -C build_xip && scripts/flash_swd.sh build_xip/sgnano.elf
```
- **FB ありビルドとは組み合わせられない**（CMake が止める）。PSRAM からの表示用の取得と XIP が QMI を奪い合うため（`copy_to_ram` にした理由そのもの）。

### 回収量
| ビルド | `.text`+`.rodata` の SRAM | SRAM の残り |
|---|---|---|
| FB あり・全体 SRAM（`build/`、既定） | 161 KB | 1,376 B |
| FB なし・全体 SRAM（`build_nofb/`） | 161 KB | 2,928 B |
| **FB なし・XIP（`build_xip/`）** | **0**（SRAM の関数は `.data` の 9KB に含まれる） | **162,672 B** |
FB なし同士で比べて **+159,744 B**。

### 実測（2026-10-02、同じ手順: 起動 -> モード5 12秒 -> モード6 10秒）
| | モード5 `pair_max` | モード6 `pair_max` | モード6 + オブジェクト48 | アプリ時間 |
|---|---|---|---|---|
| FB なし・全体 SRAM | 56/59 µs | 36/35 µs | 49/51 µs | 149〜153 µs |
| FB なし・XIP | 57〜58/63〜64 µs | 37〜42/40〜44 µs | 51/58 µs | 183〜213 µs |
- **`underrun` / `fifo_stall` / `recover` はすべて 0**。12タイミングの巡回と実機自己検証（`0 mismatched`）も通った。
- **アプリ時間が 35〜60µs 延びる**（アプリの処理がフラッシュから動くため）。窓 約1.47ms に対して 200µs 程度で余裕はある。
- **core1 の1ペアが、ときどき（毎秒1回以下）約8µs 長くなる**。仕事量によらず一定（オブジェクトを出しても +7〜8µs）で、
  その瞬間 core0 は `video_wait_render_done()` の中で **TinyUSB（`usbkbd_task`）をフラッシュから実行**していた
  （core0 がいるループの段を core1 が記録する一時計測で確認）。core1 自身はフラッシュを踏んでいない（下記の検査で確認）。
  仕組みは特定できていない（バスの共有部分での待ちと推測）。頻度とタイミングは計測コードを足すたびに変わった。
  予算 127µs に対して最悪 64µs なので実害はない。**消したければ TinyUSB を SRAM に置き直す**ことになるが、回収量が減る。
- **バンクの取り合いではない**: 主 SRAM の前半と後半で別のバンク群になっている（と理解している）ので、
  XIP でデータが前半に寄ったのが原因かと考え、`.bss` の先頭に詰め物を入れて全体 SRAM のビルドと同じ番地へずらしたが、変わらなかった。
- **未確認: CD 再生の `underruns`**（申し送りの完了条件の1つ）。光学ドライブとオーディオ CD が要る。
  PSRAM への先読み書き込みと XIP が QMI を共有するので、転送速度が落ちないかを見ること。

### 配置の検査を広げた（`scripts/check_sram_funcs.py`）
全体を SRAM に写すビルドでは、どこを呼んでも SRAM なので**検査が素通りしていた**。XIP で初めて意味を持つ。
- 直接呼び出し（`bl`）に加えて、**末尾呼び出し（`b` / `b.w` / 条件分岐）**の飛び先も見る。
- SRAM の関数の定数プール（`.word`）に **XIP の窓（0x10000000〜0x14000000）を指す値**があれば失敗にする
  （XIP では `.rodata` もフラッシュに残るので、熱い経路が表や文字列を読むとフラッシュを踏む）。
- 関数ポインタ経由の呼び出し（`blx rN`）は飛び先が分からないので一覧を出す（いまは0件）。
- ベクタテーブルは起動時に SRAM へ写される（`__pre_init_runtime_init_install_ram_vector_table`）ので、割り込みの入口でフラッシュは読まない。

### 【解決・2026-10-03】書き込みの直後に core1 が描かない — 原因は OpenOCD のリセット手順
**症状**: `pair_max=0/0`（または `x/0`）、`underrun` が増え続ける。申し送りの未解決「RGB555 で core1 が描画しない」と同じもので、
**NONE でも起き、画面モードとは関係ない**。SWD で書き込み・リセットした直後にだけ起きる（9回に1回程度）。
- **正体**: core1 は描画を始めたあとに**リセットされてブートROM に戻り**、起動の合図を待って `wfe` で眠り続けていた。
  止まった状態で（`halt` せずに）読んだ値:
  - core1 の PC（`DWT_PCSR` = 0xE000101C、止めずに読める）= **0x000000d8（ブートROM）**
  - core1 の DHCSR = `0x01140001`（S_SLEEP。S_HALT ではない = デバッガに止められているのではない）
  - `pair_abs[1]` がフレーム0のペア197で止まり、`video_core_frame_done[1]=0xffffffff`、`render_timeout[1]=0`
  （`render_step()` が呼ばれていれば遅れたペアを飛ばして進むはずなので、core1 は描画のループにいない）
- **原因**: OpenOCD の `rp2350.cfg` は両コアを SMP として扱い、`reset` で **core0 -> core1 の順に1コアずつ
  SYSRESETREQ を書く**（`ocd_process_reset_inner` の `foreach t $targets { $t arp_reset assert }`）。
  core0 のリセットでファームが動き出して core1 を起動したあとに、core1 へのリセットが遅れて届くと core1 だけが戻される。
  届くのが core1 の起動前なら無害なので、起きたり起きなかったりする。
- **対処（`scripts/flash_swd.sh`）**: リセットを **`cold_reset`**（DP の CDBGRSTREQ でチップ全体を1回だけ）に替えた。
  書き込みは `program $ELF verify` -> `cold_reset` -> **両コアの** C_DEBUGEN を落とす。`--reset` も同じ。
  **直した手順で書き込み・リセット計55回、core1 が止まったのは0回。**
- **外れた案**: core0 だけの構成（`set USE_CORE cm0`）で `reset` すると、**1回おきにファームが起動しなくなった**
  （コアごとの SYSRESETREQ はチップ全体のリセットではなく、周辺回路が前の状態のまま残るため）。
- **【副産物】C_DEBUGEN は両コアとも落とす**。OpenOCD は接続（`init`）するだけで両コアの C_DEBUGEN を立てる
  （実測 `0x01100001`）。以前は core0 にしか書いていなかった。**`mdw` で様子を見たあとも C_DEBUGEN が立ったまま**になるので、
  TinyUSB の assert で CPU が止まる（BKPT）可能性がある。見たあとは `scripts/flash_swd.sh --reset` で戻すか、両コアに書いておくこと。
- **測定の手順**: 測る前に「両コアが描いているか」を確かめる。実行したまま `render_core_next` を 0.3秒あけて2回読み、両方の値が進んでいれば正常。

### 【未解決】ファームそのものが起動しないことがある（直した手順で 55回中1回）
フレーム数も変数もすべて0のまま、両コアとも眠っている。既知の「QSPI が中途半端な状態で止まる」と同じ形。
**仮説（未確認）**: PSRAM の CS は GP0。RP2350 の GPIO はリセット直後にプルダウンが有効なので、基板にプルアップが無ければ
リセット直後に PSRAM が**選択状態**になる。QPI モードのまま残った PSRAM が、ブートROM のフラッシュ読み出しに応答してデータ線を乱す、
というもの（「フラッシュの ID が毎回違う値で読める」症状と合う）。
**次に起きたら読むもの**（止めずに `mdw`）: `0xd0000004`（SIO GPIO_IN の bit0 = GP0 の入力レベル）、
`0x40038004`（PADS_BANK0 GPIO0。PUE/PDE）、両コアの `0xE000101C`（PC）。GP0 が Low なら仮説どおり。
直すなら基板に GP0 のプルアップ（例 10kΩ）を足すのが筋。ソフトでは、ブートROM より前には手が出せない。


## 進捗レポート（PDF）
`docs/sgnano_report_2026-09-26.pdf`。できること・できないこと・資源の使用状況・今後の検討材料をまとめたもの。
- 生成: `python3 scripts/make_report.py [出力先.pdf]`（reportlab が要る: `pip3 install reportlab`）
- フォントは **Noto Sans JP / Noto Sans Mono（SIL OFL 1.1）**。再配布できるものを選んである。
  `scripts/fetch_fonts.sh` が Google Fonts の可変フォントを取得し、`fontTools` で
  wght を固定した静的インスタンスへ変換して `docs/fonts/` に置く（TTF 自体は約11MB なので git に入れない）。
  **Noto Sans CJK の `.ttc` は CFF アウトラインなので reportlab では読めない。** 可変 TrueType からの変換が要る。
- **【重要】`MONO()` に日本語を渡さない。** Noto Sans Mono に日本語グリフが無く、**黙って消える**
  （最初これでコード中の日本語コメントが欠落した）。コード片は ASCII だけにし、説明は本文に書く。

### X に貼る紹介画像
`docs/sgnano_card.png`（1600x900）。`python3 scripts/make_card.py [出力先.png]` で作る。
800x450pt の PDF を PyMuPDF で 144dpi にラスタライズしている（`pip3 install reportlab pymupdf`）。
**「動いている（実機で確認済み）」の欄には、実機で確認していないものを書かないこと。**
音源は最大8音の設計だが実装は2音、オブジェクトは1ラインあたり32個まで、といった条件を落とさない。

## ビルド構成の整理と SRAM の可視化（T1・2026-09-27）
初期の申し送りの T1（2026-09-27。当時の申し送りは 2026-11-05 に削除。記録は git 履歴）。

### `scripts/sram_report.py` — .map を機能別に集計する
`python3 scripts/sram_report.py [build/sgnano.elf.map] [-o out.md] [--quiet]`。
**ビルドのたびに CMake の POST_BUILD が走る**ので、普段は意識しなくてよい
（`build/reports/sram.md` に出力 + 要約1行）。
- **残量は「セクションの足し算」ではなく配置の末端（最大 VMA+size）で見る。**
  足し算では整列のすき間（実測 7KB）が漏れ、実際より空いて見える。
- **種別は出力セクションで決める。** 入力セクション名だけで数えると、
  破棄セクションや配置先の違いで 1〜2 割ずれる（最初これで .text を 8KB 多く数えた）。
- **`copy_to_ram` では `.rodata` も RAM に載る**ので分けて数える（`__in_flash` の候補）。
  実測 **26,388 B**。中身はほとんどがログの文字列リテラル（`*.str1.4`）。
  ただし**フラッシュを読むと XIP が動く**ので、ホットパスから参照されるものは移さないこと。
- 閾値: `-DSGNANO_SRAM_WARN_BYTES`（既定16384、0で無効）/ `-DSGNANO_SRAM_FAIL_BYTES`（既定0）。

### 外せるようにしたもの（実測の回収量）
| オプション | 既定 | 切ったときの残量 | 回収 |
|---|---|---|---|
| （素のまま） | ― | 3,204 B | ― |
| `-DSGNANO_DIAG_AUDIO=OFF` | ON | 27,892 B | **+24,688 B** |
| 上 + `-DSGNANO_USB_LOG_RAM=OFF` | ON | 31,996 B | **+28,792 B** |
| `-DSGNANO_PSRAM_FB=OFF` | ON | 12,948 B | **+9,744 B** |
- `SGNANO_DIAG_AUDIO` … `test_tone_buf` 8KB（`A` キー）+ `cap_buf` 8KB（`C` キー）とその処理。
  切ると呼ばれても「not built in」と言うだけになる。**`audio_stop_test_tone()` は
  通常再生の経路から必ず呼ばれる**ので、空実装を残すこと。
- `SGNANO_PSRAM_FB` … RGB555 / CLUT8 / CLUT4 の経路（取得DMA 2本・CLUT展開・パレット表）。
  **PSRAM 自体は CD の先読みで使い続ける。**外れるのは「表示のための取得」だけ。
  OFF のとき `vga_set_mode()` と `v` キーは NONE 以外を断る（黙って無視しない）。
  **実機で確認済み（2026-09-27）**: `underrun=0 fifo_stall=0 recover=0 pair_max=55/58us`、
  実機自己検証 `0 mismatched pixels of 76800` と、FB ありビルドとまったく同じ。

### 【重要】RGB 出力 PIO の1画素サイクル数（申し送り §3 #1 の答え）
**PIO の分周は 1（PIO クロック = clk_sys）で、ドット周期は遅延スロットで作っている。**
`out pins,16 [11]` + `out pins,16 [10]` + `jmp` = 24clk で 2画素（= 1画素 12 sysclk）。
- したがって **ドットクロックの分周 D は「PIO 分周 k」と「1画素のサイクル数 c」の積**で作れる。
  2画素ループなら 2c = a+b+3（a,b ≤ 31）なので **c は 2〜32 の任意の整数**。
- 申し送りの「÷14 が使えるのは1画素 1・2・7 サイクルのときだけ」という前提は**当たらない**。
  **÷14（c=14）も ÷15（c=15）も ÷28（c=28）も、分周1のまま作れる。**
  ÷35 は c=35 が上限超だが、1画素ループ（`out [31]` + `nop [d]` + `jmp` = 34+d）にすれば
  ÷35〜÷65 まで届く。**÷36・÷48・÷60 も同様に分周1で作れる。**
- **PIO 分周を 1 以外にするのは避けたほうがよい。** HSYNC 用 SM は sysclk を直接数えており、
  IRQ フラグ4 の受け渡しが「c+2 サイクルで最初の画素」という前提に乗っている。
  分周 k にすると受け渡しに最大 k-1 サイクルの揺らぎが乗る。
- **PIO0 の命令メモリは 32 語中 27 語使用（hsync 21 + rgb 6）で、空きは 5 語。**
  周波数ごとに別プログラムを常駐させる余裕はない。**モード切替のたびに読み込み直すこと**
  （表示経路はどのみち作り直すので、そこに載せられる）。

### 【重要】`vga_ring` の先行28ラインの根拠（申し送り §3 #5 の答え）
**28 は実測から決めた値ではなく、リングの上限。** `_Static_assert` が
`VGA_RING_LEAD + 2 <= VGA_RING_LINES`（= 30 以下）を課しており、そこから 2 引いただけ。
- リング本数 32 の根拠は `VGA_V_ACTIVE % VGA_RING_LINES == 0`（480 が 32 で割り切れる）。
  こうするとスロットの対応がフレームをまたいでも変わらない。
- 予約している 2 本は表示側（データch が持つ1ライン分の先行 + 表示中のライン）。
- **実際に使っている余裕は `min_ready` = 25 で、負荷によらず一定**（CLUT4 でも RGB555 でも 25）。
  つまり 28 本すべてが要るわけではない。
- **浅くできるかは `scripts/test_pairs.py` で先に確かめられる**（C と同じ式でスケジューラを再現し、
  遅れを注入して underrun を数える）。ローレゾ専用経路は PSRAM 取得が無いので、
  遅延の源が1つ減る。**実機の前にホストで確かめること。**
- なお **モード6（320幅）ではスロットが 640B で足りる**ので、本数を変えなくても 20KB 戻る。

### 申し送り §3 の未決事項の決着（2026-09-27、ユーザー決定）
| # | 項目 | 決定 |
|---|---|---|
| 1 | RGB 出力 PIO の1画素サイクル数 | **調査で解決**。分周1 + 遅延スロットなので ÷14 も ÷15 も可（上記） |
| 2 | 24kHz の同期極性 | **H・V とも負論理**（31kHz と同じ） |
| 3 | 31kHz の 256 幅 | **512幅 + 左右64画素の余白**。ドットクロックは 25.2MHz のまま変えない |
| 4 | 31kHz の 320x200 | **縦2倍で400、上下40ライン余白**（60Hz を維持し、320x240 とテンポを揃える） |
| 5 | `vga_ring` の先行28ライン | **調査で解決**。リングの上限であって実測根拠ではない（上記） |
| 6 | 起動時の周波数選択 | 当面 31kHz 固定。必要になってから |
| ― | SRAM 警告の閾値 | **16KB**（`SGNANO_SRAM_WARN_BYTES` の既定のまま） |

## 静的解析と文書の基盤（T2・2026-09-27）
`ninja reports` で `build/reports/` に docx を揃える（`scripts/make_docs.sh`）。
**道具が無いものは飛ばして先へ進み、最後に「飛ばしたもの」を並べる**（止めない）。

### 道具立て — **`sudo` が使えないので、すべて user-local に入れた**
この環境の `sudo` はパスワードを求めるため apt が使えない。入れたものと入れ方:
| 道具 | 入れ方 | 版 |
|---|---|---|
| pandoc | GitHub の静的バイナリを `~/.local/bin` へ | 3.5 |
| doxygen | 公式のビルド済み Linux バイナリを同上 | 1.12.0 |
| lizard / sarif-tools | `pip3 install lizard sarif-tools` | 1.24.0 |
| cppcheck | ソースから `-DCMAKE_INSTALL_PREFIX=$HOME/.local` でビルド | 2.18.0 |

**まだ入っていない（`sudo` が要る）**:
- **LibreOffice** … Doxygen の RTF を docx にするのに要る。無い間は HTML と RTF まで。
  `sudo apt install libreoffice-writer`
- **graphviz** … Doxygen の呼び出し図。無くても文書は出る。`sudo apt install graphviz`
- 自前のレポート（SRAM・スタック・複雑度）は **pandoc で直接 docx にできる**ので影響なし。
  SARIF も **sarif-tools が python-docx で直接 docx を書く**ので LibreOffice は不要。

### 【重要】GCC が 10.3.1 なので `-fanalyzer` の SARIF は使えない
`-fdiagnostics-format=sarif-file` は **GCC 13 以降**。この SDK のツールチェーンは 10.3.1。
`-fanalyzer` 自体は 10 にもあるが、C の解析はまだ粗く、SARIF に載せられない。
**新しいツールチェーンを入れるまで保留**とし、静的解析は cppcheck で行う。
【追記】GCC 14.2.1 を入れて `-fanalyzer` を実施した（「GCC 14 への差し替え」の節。自前のコードの指摘は0件）。

### 成果物
| ファイル | 中身 |
|---|---|
| `sram.md` / `.docx` | 機能別の `.text`/`.rodata`/`.data`/`.bss`、大きい確保、`__in_flash` の候補 |
| `stack.md` / `.docx` | 関数ごとのスタック使用量（`-fstack-usage`）。**最大 560 B / core1 は 2KB** |
| `lizard.md` / `.docx` | 循環的複雑度。**CCN 15 超が 31 関数、最大は `handle_key` の 111** |
| `cppcheck.sarif` / `.docx` | 静的解析 |
| `doxygen/html/` | API 文書。`sram.html` / `isr.html` / `core1.html` が台帳 |

### `@sram` / `@isr` / `@core1` の台帳（申し送り 2.7）
`__not_in_flash_func` の **31関数すべて**に Doxygen のタグを付けた。Doxygen が一覧ページを作る。
- `@isr` … ライン割り込み（優先度0）か描画IRQ の文脈で動く（6件）
- `@core1` … core1 でも動く（描画は両コアが同じ関数を通る。23件）

### 【重要】台帳は `scripts/check_sram_funcs.py` が機械的に裏づける
**これまで objdump を目で見て確認していたものを、毎ビルド自動で確かめるようにした。**
ソースから `__not_in_flash_func(名前)` を集め、ELF のシンボル表と逆アセンブルを突き合わせて
(1) その関数が SRAM にいる (2) `bl` の飛び先がすべて SRAM、を確かめる。
- 実測（2026-09-27）: **対象31関数、うち16件はインライン化されてシンボルが残らない**
  （呼び出し元が SRAM にいれば問題ない）。残り15件は**すべて SRAM、飛び先も SRAM**。
- CMake の POST_BUILD に入れてあるので、**フラッシュ上の関数を呼ぶコードを書いた時点で気づける**。

### 整理の的（lizard の結果）
| 関数 | CCN | 行数 |
|---|---:|---:|
| `handle_key`（main.c） | **111** | 335 |
| `ufi_finish`（usbufi.c） | **96** | 294 |
| `main`（main.c） | **65** | 297 |
| `parse_pad`（usbpad.c） | 48 | 102 |
| `parse_mouse_report`（usbmouse.c） | 42 | 78 |
`handle_key` は画面モード体系（申し送り 2.2）を入れるときに必ず触る場所なので、
**T3 の前に表引きへ直すのが順当**。

### 静的解析の初回結果と、直したもの（2026-09-27）
cppcheck 2.18.0 を自前コードだけに当てた初回:
| 指摘 | 場所 | 対応 |
|---|---|---|
| `Condition 'k<4' is always true` | `main.c` の USB メモリ表示 | `USBMSC_MAX` が 4 なので冗長。上限を1つの定数にまとめた |
| `Variable 'n' is assigned a value that is never used` x2 | 同上 | `n +=` の結果を使っていなかった。**ついでに本当の不具合も直した**: `snprintf` は切り詰めても「書けたはずの長さ」を返すので、`buf + n` が範囲外になり得た。丸めを入れた |
| `%u requires 'unsigned int' but the argument is 'signed int'` | `audio.c` の `v < 4 ? 1 : 2` | `1u : 2u` にした |
| `unusedStructMember` x2 | `font.c` の `font_block_entry_t` | **意図的**（ROM の並びを表す）。理由を書いて `cppcheck-suppress-begin/end` で抑止 |
| `#error "sadd8/sel が使えない"` x2 | `lowres.c` | 解析側の設定漏れ。`-D__ARM_FEATURE_SIMD32=1` を渡して解決 |
**結果: error 0 / warning 0**（残りは「分岐が多くて全部は追っていない」という note のみ）。
- **`--output-format=sarif` は cppcheck 2.16 以降**。Ubuntu の apt 版では古いことがある。
- **抑止コメントは実際の宣言に合わせること。** `typedef struct {` を狙って書いたが実物は
  `typedef struct __attribute__((packed)) {` で、当たらずに素通りしていた。

### 【重要】ツールチェーンは SDK と別個に差し替えられる（2026-09-27）
**pico-sdk はツールチェーンを同梱していない。** `cmake/pico_pre_load_toolchain.cmake` が
`PICO_TOOLCHAIN_PATH` か PATH から `arm-none-eabi-gcc` を探すだけで、
**GCC の版数チェックも無い**（SDK 2.2.0 を `grep` して確認）。
したがって SDK 付属の 10.3.1 を残したまま、新しいものを併用できる。
- 取得: `scripts/fetch_toolchain.sh [14.2.rel1]` が Arm 公式のものを `~/toolchains/` へ入れる（**sudo 不要**）。
- 使用: `cmake -DPICO_TOOLCHAIN_PATH=~/toolchains/arm-gnu-toolchain-14.2.rel1-.../bin ...`
- **必ず別のビルドディレクトリで構成すること**（`build_*`）。`build/` を混ぜると
  「どちらのコンパイラで作った成果物か」が分からなくなる。
- `-Dpicotool_DIR=$PWD/build/_deps/picotool` を付ければ picotool の再ビルドは要らない
  （picotool はホスト用なので、ターゲットのツールチェーンとは無関係）。

#### `-fanalyzer` の構成
`-DSGNANO_ANALYZE=ON` で自前のソースにだけ `-fanalyzer -fdiagnostics-format=sarif-file` を付ける
（SDK と TinyUSB は別ターゲットなので元から対象外）。**GCC 13 未満ならテキスト診断に落とす**。
まとめて走らせるのは `scripts/analyze_gcc.sh`（翻訳単位ごとの SARIF を1つに束ねて docx にする）。

### GCC 14 への差し替え — **実測でサイズ中立**（2026-09-27）
`scripts/fetch_toolchain.sh` で Arm GNU Toolchain **14.2.Rel1（GCC 14.2.1）**を入れ、
`build_gcc14/` で構成して比べた。**SDK 側の変更は一切不要**だった。

| | SDK 付属 GCC 10.3.1 | GCC 14.2.1 | 差 |
|---|---|---|---|
| RAM（配置の末端） | 521,084 B | **521,096 B** | **+12 B** |
| 残り | 3,204 B | **3,192 B** | -12 B |
| ELF `.text` | 123,260 | 122,996 | -264 |
| ELF `.data` | 33,304 | 33,496 | +192 |
| ELF `.bss` | 355,196 | 355,208 | +12 |
**残り 3KB しかない状況でも、差し替えで溢れることはない。**
- **展開に時間がかかる**（720MB、数分）。`cc1` が出るまでコンパイラは使えないので、
  `arm-none-eabi-gcc --version` が通っても早合点しないこと
  （`cannot execute 'cc1'` で構成に失敗した）。

#### `-fanalyzer` の結果（GCC 14、`scripts/analyze_gcc.sh`）
**自前のコードの指摘は 0 件。** 出た7件はすべて SDK / TinyUSB のもので、
`mutex.c` の buffer overflow、`usbh.c` の null 参照、`hid_host.c` の未初期化値など。
- **SDK のヘッダは自前の翻訳単位へインライン展開されるので、対象を自前ソースに絞っても
  SDK 由来の指摘が混ざる。** 束ねるときに URI で落とし、重複も一意化している
  （`KEEP_SDK=1` で残せる）。
- GCC は翻訳単位ごとに `.sarif` を吐くので、1つにまとめてから docx にする。

### 【重要・2026-09-27】`.map` のサイズを素直に足してはいけない
`sram_report.py` が GCC 14 のビルドで `.rodata` を **50,079 B** と報告したが、
ELF の `.data` は 33,496 B しかなかった。**約2倍に数えていた。**
- 原因は **マージされる文字列セクション**（`.rodata.<関数名>.str1.4`）。
  `.map` には**マージ前の大きさ**が載り、実際には重なって配置される。
  見分ける目印は、連続する2件が**同じアドレス**に載っていることと、
  `(size before relaxing)` の行。
- → **次のエントリまでのアドレス差で実寸を出す**ようにした（`effective_sizes()`）。
  直後に ELF のセクションサイズと突き合わせて、整列のすき間ぶんの差に収まることを確認する。
- **GCC 10 でも同じ誤りは起きていた**（26,388 → 正しくは 26,221）。桁が小さくて気づけなかった。
  **新しい環境で桁が変わって初めて露見した。**

### 指摘の増加を見張る（`sarif diff`）
`docs/baseline/cppcheck.sarif` を基準に、`ninja reports` のたび `sarif --check warning diff` で比べる。
**増えていればスクリプトが異常終了する**（`build/reports/cppcheck_diff.txt` に差分）。
増やしてよいと判断したときだけ `bash scripts/make_docs.sh --baseline` で基準を更新する。

### Doxygen の docx 化は問題なし（2026-09-27、`libreoffice-writer` 導入後）
【訂正 2026-10-25】ソースにシフト JIS に無い字が増えて RTF が崩れ、docx はやめた（この文書の末尾の同じ日の節）。
申し送り 2.7 の「**要確認**: 日本語 RTF の文字化けの有無」は **問題なし**。
`refman.docx`（9.6MB）に日本語 20,550 文字が残り、`@sram` 台帳の見出し
「SRAMに置く関数」もそのまま出る。HTML 経由の代替案は不要だった。
`graphviz` も入ったので `HAVE_DOT` / `CALL_GRAPH` / `CALLER_GRAPH` を有効にし、**呼び出し図 863 枚**。


### 【重要・2026-09-27】2のべき乗の整列は、手前が数バイト増えるだけで数KB持っていく
printf を1行足しただけで **SRAM が 5,108 バイト足りなくなった**。
原因は `stream_buf` が **8192 バイト整列**（DMA のリングの要求）で `.bss` の先頭に置かれること。
`.data`/`.rodata` が少し増えると `.bss` の開始がずれ、リンカが整列に合わせて**最大 8KB の詰め物**を入れる。
- **これが「SRAM の残りが 3,204 バイトから動かない」ように見えていた正体。**
  詰め物が増減を吸収していたので、変更しても残量が変わらなかった。
- **対処1**: `AUDIO_STREAM_FRAMES` を 2048 -> **1024**（4KB、約23ms）。
  バッファ 4KB と詰め物の最悪値 4KB を取り戻した。CD の経路は PSRAM に40秒ぶん貯めてから
  1セクタ（588フレーム）ずつ渡すので 23ms で足りる。
- **対処2**: `scripts/sram_report.py` が**出力セクションの境目の詰め物を出す**ようにした。
  実測で `.bss の手前に 4,088 B` と出る。`. = ALIGN()` は `.map` に明示のエントリを残さないので、
  セクションの先頭と前の終端の差で見るしかない。
- **読み方**: 詰め物が 4,088 B あるということは、**`.data`/`.rodata` はあと 4KB ほど
  増やしても `.bss` の位置が動かない**（その先で一気に効く）。



### SRAM の 4KB の崖をもう一度踏んだ（2026-10-03）
`usbkbd.c` の分割（+0.6KB）と `ufi_finish` の書き直し（+0.9KB）で `.data` の終わりが 0x2002A000 を 636 B 越え、
`.bss` の先頭の `stream_buf`（4KB 整列）が 0x2002B000 へ押し出されて **2,720 B 溢れた**。
- **対処**: 熱い経路から読まない定数をフラッシュに置いた（`__in_flash`）。タイミング表 `table`（576 B）、
  キーボードの文字の表 `us_tbl`（256 B）・`jis_diff`（51 B）。`check_sram_funcs.py` が「フラッシュを指す定数を熱い経路が持っていない」ことを確かめる。
- **【落とし穴】無名の構造体の配列では、属性を型の後ろに書くと型にかかって効かない**（`-Wattributes` の警告だけが出る）。
  変数名の後ろに書くこと: `static const struct {...} jis_diff[] __in_flash("kbd") = {...}`。
- 結果: 残り 1,376 B、**詰め物 764 B**（次に溢れるまでの余裕）。

### T7 の残り: XIP ビルドで CD 再生（2026-10-03）— **完了条件をすべて満たした**
光学ドライブ `1132:4511` + オーディオ CD。`'` でトラック1を30秒（先に 2250 セクタを PSRAM へ貯めてから鳴らす）。
| | XIP（FB なし） | 既定（FB あり・全体 SRAM） |
|---|---|---|
| 先読みの速さ 平均/最大 | 60 / 73 KB/s | 60 / 73 KB/s |
| 再生 | 30秒最後まで、75 sectors/s、44100 frames/s | 同じ |
| CD の underruns | **0** | **0** |
| 映像 underrun / fifo_stall / recover | 0 / 0 / 0 | 0 / 0 / 0 |
- 先読みの速さは USB のバルク転送の上限で決まっていて、XIP でも落ちない。
- XIP の先読み中の `pair_max`（モード5）は 56〜58/58〜64µs で、CD を使わないときの XIP（57/63µs）と同じ。
- **測定中にユーザーが USB キーボードで操作していた**（`f`、`v`）。`[kbd] key` の行で分かる。
  【追記】**画面をモード0（表示なし）にするための操作**だった（ユーザーの説明）。CD 再生の結果には影響しない。
  画面モードが変わると `pair_max` が大きく動くので、比べるときは `[scr]` と `[kbd] key` の行も確かめること。
- この測定の1回目の書き込みで、また**ファームが起動しない**症状が出た（積み残しの3番）。そのときは GP0 を読んでいなかった。
  判定の道具（一時ファイル）は、起動していないと分かったら GP0 の入力レベル・パッド・IO の状態と両コアの PC も読むようにした。

### 表示用メモリのアリーナ（vmem、2026-10-03）— SPEC_vram_alloc.md の P1〜P4
**狙い**: SRAM の残りが 1,376 B、4KB の崖まで 764 B しかなかった。表示用のバッファを、使うときに・使う大きさで置けるようにする。
申し送り 2.6 の「アリーナは採らない」は、最大の消費をモード5 が決めるという点ではいまも正しい。狙いは「大きさを選べる」と「崖を消す」。

#### つくり（`src/mem/vmem.c`）
- 範囲は `__end__`（`.bss` の終わり）〜 `__HeapLimit`（SRAM の末尾 0x20080000）。リンカのヒープ領域をそのまま使う。
  スタックは SCRATCH_X / SCRATCH_Y にあり、この範囲には何も無いことを確かめた。`malloc` を呼ぶ関数も無い（`_malloc_r` も）。
  念のため `--wrap=_sbrk` で sbrk を常に失敗させる。
- **固定**は上から積み下げる（末尾は 64KB 境界なので、4KB 整列の `stream_buf` が詰め物なしで末尾に載る）。
  **面**は下から先頭適合で取り、返したら隣の空きと結合する。管理表は静的な32件。
- 見張りの語: 面はブロックの後ろ、固定はブロックの**下**に置く（後ろに置くと、4096 B のブロックが 4100 B になって
  4KB 境界から1つ下がり、4KB 近く無駄にした。ホスト試験で見つけた）。2つ目以降の固定は 整列-4 B まで余りが出る。
- 実機の配置（既定）: 固定 = audio stream（0x2007F000、4KB 整列）・precomp・wave、面 = テキスト 50KB・ローレゾ 4ブロック。

#### 確かめ方
- `scripts/test_vmem.py`: 乱数で確保・解放を 20,000 回。区画が隙間なく覆う・重ならない・整列・中身・見張り・全解放後に1区画。
- `scripts/test_all.sh`: ホスト試験をまとめて回す（C7 で `test_timing` / `test_pio_gen` を回し忘れ、壊れていたのに気づかなかったため）。
- `check_sram_funcs.py`: 熱い経路から `vmem_*` を呼ばないことも見る（copy_to_ram では番地で見分けられないので名前で）。

#### P1 単独ではリンクできない
P1 のコミットだけでは SRAM が 3,508 B 溢れる。アロケータのコードぶんで 4KB の崖を越え、それを消すのが P2 だから。
P1 と P2 は一緒に作って確かめた。**bisect のときは P1 を飛ばすこと。**

#### 切り分けで外れたもの（アロケータを入れてから再起動が出た件）
アロケータを入れたビルドで、起動直後に光学ドライブを認識したところでウォッチドッグの再起動が続いた。
音源のバッファの置き場所（音源を外しても出る）、malloc（呼び出し元なし）、アリーナとスタックの重なり（無い）を順に潰したが、
**変更前のビルドでも同じ手順で再起動した**（2回目で2回）。アロケータとは無関係の、元からの USB の問題（usb.md）。

### 【観察】ブートROM で止まった回の GP0（2026-10-03）
上の再起動のあとブートROM でロックアップした回に、止めずに読んだ値: `SIO GPIO_IN` の bit0（GP0）= **0（Low）**、
`PADS_BANK0 GPIO0` = `0x116`（**PDE=1、プルダウン有効**）、`IO_BANK0 GPIO0_CTRL` = `0x1F`（機能なし）。
リセット直後の GP0（PSRAM の CS）がプルダウンで Low になり、ブートROM のフラッシュ読み出しの最中に PSRAM が選ばれたまま、
という仮説と合う。**基板に GP0 のプルアップ（例 10kΩ）を足せば直る見込み。**

### PSRAM のアリーナ（2026-10-04、SPEC_vram_alloc.md の P6）
`vmem.c` を「アリーナ1つぶんの構造体（`arena_t`）」で動くように書き換え、SRAM 用（`vmem_*`、従来どおり）と
PSRAM 用（`pmem_*`）の2つを持つ。PSRAM 側は見張りの語を書かない（PSRAM への CPU の書き込みには時間帯の決まりがある）。
- 起動時に `psram_init()` が通れば `pmem_init_default()`（PSRAM 全体 8MB、非キャッシュ窓）。
- 決め打ちだった3か所を置き換えた: **FB**（600KB、固定、上から。0x1576a000）、**CD の先読み**（7,056,000 B、再生のあいだだけ）、
  **アプリ時間の書き込み試験**（256KB、試験のあいだだけ）。
- 実機: FB の表示（モード2）`underrun=0 fifo_stall=0`、書き込み試験 61.1 MB/s（従来どおり）、CD 再生で 7MB を取り、止めると返る。
  Ctrl-A で `[pmem]` 一覧も出る。ホスト試験 `test_vmem.py` に PSRAM 側の確認を足した。
- SRAM の実行時の空きは **2,760 B**（2026-10-04、モード5）。2台目のドライブの状態・PSRAM の管理表・この数日のコードのぶん減った。

### ログの文字列をフラッシュに残す（2026-10-04、`SGNANO_STR_IN_FLASH`、既定 ON）
SRAM の実行時の空きが 2,760 B まで減ったので、RAM に載っていた `.rodata`（約33KB）のほとんどを占める
**ログの文字列（`*.str1.*`）をフラッシュに残す**ようにした。`copy_to_ram` のリンカスクリプトは `.rodata` を丸ごと RAM へ写すが、
構成のときに SDK のスクリプトを読み、フラッシュに残す `.rodata` の節に1行足した写し（`build/memmap_sgnano.ld`）を作る
（リンカは最初に当てはまった節に置く。SDK のスクリプトが変われば構成で止まる）。どのファイル・関数をフラッシュへ置くかは
`ld/placement.cmake` にまとめてある（2026-10-29 に CMakeLists.txt から移した）。
- **映像まわり（`src/video/`）と画面のステータス（`status.c`）の文字列は RAM に残す**（`EXCLUDE_FILE`）。
  毎フレームの表示や画面モードの切り替えで読まれるため。
- 熱い経路（割り込み・描画）が文字列を読まないことは `check_sram_funcs.py`（フラッシュを指す定数）が見張る。
- 実測（FB を表示するモード2、詳細ログを大量に出す試験。1回目 / 2回目 / 3回目の fifo_stall の累計）:

  | 置き方 | SRAM の使用 | 切り替え時 | 大量のログ |
  |---|---|---|---|
  | 全部 RAM（従来） | 257,420 B | 0 | 0 / 0 / 0 |
  | 全部フラッシュ | 227,308 B | 8 | +13, +2, +2 |
  | **映像・ステータスを除いてフラッシュ** | **234,508 B** | 2 | +12, 0, 0 |
  | さらに `src/app/` も除く | 237,612 B | 3 | +14, 0, 0（効果なし） |
- 結論: **普段（毎秒のログだけ）は FB 表示中でも30秒間 0**。FB を表示しているときに USB の診断（`U` など）を
  **初めて**出すと十数ライン乱れる（2回目以降はキャッシュに載るので0）。NONE のモード（既定のモード5 など）では出ない。
  切り替えのときの数回は、グリフの展開がフォント ROM（フラッシュ）を読んでキャッシュから文字列を追い出すためと見ている。
- 実行時の空き（モード5）: **2,760 B → 26,056 B**。全部 RAM に戻すなら `-DSGNANO_STR_IN_FLASH=OFF`。

### 【2026-10-04】アプリの作業領域（`app_alloc`、`SPEC_vram_alloc.md` の項目7）
- `src/mem/appmem.c` / `appmem.h`。アリーナから**面と同じ寿命**（返すまで持つ）でアプリに配る口。
  - `app_alloc` / `app_free` は SRAM のアリーナ（`vmem_*`）、`app_alloc_psram` / `app_free_psram` は PSRAM のアリーナ（`pmem_*`）
  - アプリが取ったもの（最大16個）を記録し、`app_free_all()` でまとめて返せる（アプリを切り替えるとき・返し忘れの掃除）。
    取った側と違う関数で返そうとしたら断る（SRAM のものを `app_free_psram` で返すなど）
  - 失敗は NULL。黙って小さくしない
- 呼ぶのは core0 の冷たい経路だけ。`check_sram_funcs.py` の見張りを `vmem_*` から `pmem_*`・`app_alloc*`・`app_free*` まで広げた
- PSRAM の領域へ CPU が書くのは、FB を表示しているときはアプリ時間だけ（既存の決まりのまま）
- 試験: ホスト（`test_vmem.py` に確保・整列・取り違え・まとめて返す・上限を追加）と実機の **Ctrl-W**
  （SRAM 8KB と PSRAM 64KB を取り、書いて読み返し、一覧を出して全部返す。モード5 で `0 mismatches`、返したあとアリーナの空きが元に戻る）。
  Ctrl-A の一覧の末尾にもアプリが取ったものを出す

### 【2026-10-04】「ファームが起動しない」（積み残し）を `W` で再現した
- `W`（わざと止めてウォッチドッグで再起動）を繰り返すと、数回に1回、**両コアがロックアップ**（DHCSR の S_LOCKUP、PC=0xFFFFFFFE）
  したまま戻らない。UART には何も出ない。そのとき **GP0（PSRAM の CS）は Low、パッドはリセット直後の既定値（プルダウン、`PADS0=0x116`）**。
  仮説（CS が Low だと PSRAM がブートROM のフラッシュ読み出しに応答する。PSRAM は QPI モードのまま残っている）どおりの値
- **ソフトでは防げなかった**: GP0 をプルアップにし、ウォッチドッグの再起動でパッドをリセットしないよう `PSM_WDSEL` から RESETS を外し
  `RESETS_WDSEL` で「パッド以外」を指定したが、再起動のあとはパッドも `RESETS_WDSEL` も既定値に戻っていた（チップ全体のリセットか
  ブートROM がリセットしている）。この変更は取り除いた。**基板で GP0 にプルアップ（10kΩ 程度）を足すのが筋**
- 観測の注意: OpenOCD は接続するだけで C_DEBUGEN を立て、TinyUSB の assert が BKPT で core0 を止める（PC が 0xFFFFFFFF ばかりになる）。
  止めずに PC を読むときは、接続直後に `poll off` してから両コアの DHCSR に `0xA05F0000` を書く
- `scripts/flash_swd.sh` は書き込み・リセットの前に `` ` `` を送って CD の再生を止める（`docs/notes/storage.md`）

### 【2026-10-04】キー・診断・FAT のコードをフラッシュに残す（アリーナ +24KB）
- モード5 のアリーナの空きが約 8KB まで減っていた（PNG の表示などでコードと変数が増えた）。もう少し増えると起動時にモード5 の面が開けなくなる
- **キーや USB メモリのマウントのときにしか動かないコードを、ファイルごとフラッシュに残す**（当時 `CMakeLists.txt`、2026-10-29 から `ld/placement.cmake`）:
  `usbmsc.c` `usbfat.c` `usbdiag.c` `usbiso.c` `keys.c` `keys_usb.c` `app/diag.c` `testpattern.c`（`.text` 約 22KB）。
  毎フレーム・毎回の USB の処理・CD の再生中・パッドのレポートごとに動くもの（usbufi / usbhw / usbpad / audio / lrdemo / 映像 / status）は RAM のまま
- 【注意】リンカの書き方: ファイルごとに `(.text*)` を付ける。`a.o b.o(.text*)` と並べると a.o は全部の区画（.bss・.data まで）がフラッシュ側に
  入る（最初の版でそうなり、.bss が 3.5KB 減った。書き換える変数がフラッシュに置かれる）
- PNG の解読の状態（パレット・ハフマンの表、約 2.3KB）を .bss から解読のときだけ取る作業用メモリへ移した
- 結果: アリーナ 271,508 -> 295,736 B（+24.2KB）、**モード5 の実行時の空き 7.9KB -> 32.0KB**
- FB の表示中（モード2）にこれらのキーを押したときの fifo_stall: 変更前 29 回 / 変更後 31 回（`U` `Ctrl-A` `#` `(` `Ctrl-B` x2 `%`）。
  乱れの元はもともとフラッシュにあるログの文字列で、コードを移したことによる増え方はほとんど無い。どちらも初回だけ（キャッシュに乗ると出ない）

## 【2026-10-05】ファイラーのためのコードの置き場所と SRAM
- **決まり**: FB を表示したまま**アプリ時間の外で動くもの**（USB の完了コールバック・開始後の長い仕事）は SRAM。**アプリ時間にだけ**動くもの、
  **テスト用アプリ（FB を表示しないモード）でだけ**動くものはフラッシュでよい（アプリ時間は描画が PSRAM から取り出していない）
- **SRAM が足りなくなった**: `usbfat`（29KB）・`usbmsc`（10KB）・`png.c`（9KB）・ファイラーの SRAM 側を SRAM に置いたら、アリーナが 297KB -> 225KB に
  縮み、テスト用アプリのローレゾ面（182KB）が開けなくなった。次の3つで 265KB まで戻した（テスト用アプリでの空きは約 1.8KB）
  1. **`fputs` をやめる**: ログを出すのに `fputs(buf, stdout)` を使ったら、newlib の stdio 一式（`fvwrite` `findfp` `fflush` `makebuf` …）と
     `malloc` / `realloc` / `free` が引き込まれ、約 8KB が SRAM に入った。pico の `printf("%s")` で出す
  2. **関数ごとにフラッシュへ**: `USBFAT_COLD` / `USBMSC_COLD`（`__attribute__((section(".text.flashcold.*"), noinline))`）を付け、リンカの並びに
     `*(.text.flashcold*)` を足した（`noinline` が無いと SRAM の呼び出し元に取り込まれる）。`usbfat` で約16KB、`usbmsc` で約6KB
  3. **テスト用アプリ専用のファイル**（`lrdemo.c`・`audiotest.c`）を `.rodata` ごとフラッシュへ（約10KB）
- **完了コールバックから呼ばれうる関数に印を付けない**: `vbr_done`（USB の完了）から呼ぶ `write_begin` に付けたら、一覧を読むたびに表示が乱れた
- **確かめ方**: 逆アセンブルで、RAM にある veneer（`__xxx_veneer`、フラッシュへ飛ぶ中継）と、それを呼ぶ RAM の関数を並べる。
  ```
  arm-none-eabi-objdump -d build/sgnano.elf > dis.txt
  # 行頭の <関数>: で今の関数を覚え、bl / b.w の飛び先が "__*_veneer" なら（呼び出し元, 飛び先）を出す
  ```
  呼び出し元がアプリ時間か、テスト用アプリでだけ動くかを1つずつ確かめる

## 2026-10-10 リファクタリング（TCP を載せる前）: SRAM・フラッシュの点検

- 依頼（ユーザー）: TCP を載せるため、一度リファクタリング。フラッシュの使用量・SRAM の構成も点検
- フラッシュ: 書き込む像 512KB（使える 8MB の 6.1%）。余裕は十分。制約は SRAM（テスト用アプリの空きが 860 B だった）
- 静的な SRAM を減らした（257,020 -> 246,752 B、lwIP を足して 247,336 B）:
  | 何を | 減った量 | どうした |
  |---|---:|---|
  | ファイラーの状態（ドライブの一覧・パス・選び直す名前・打った名前・開くパス・TOC） | 2.1KB | PSRAM の構造体（`filer.c` の `PS`、マクロで名前はそのまま） |
  | 試験模様の 1 ライン分のバッファとパレット | 1.8KB | FB へ 32bit ずつ直接書く・パレットは描く間だけ PSRAM から |
  | 区画の表（`usbpart.c` の `D`） | 1.6KB | PSRAM（初めての usbpart_poll で取る） |
  | libc の `qsort` | 1.4KB | 自前のシェルソート（`fio.c`） |
  | ゲームパッドのキー・診断からしか呼ばない関数 8 個 | 1.0KB | `USBPAD_COLD`（フラッシュ） |
  | 光学・FDD の受け場 2 台分 | 2.4KB | 1 つを共有（`ufi_shared`）。塞がっていれば 2ms 後へ回す |
- 【踏んだもの】ファイラーの状態を PSRAM に移したら、PNG を開いたフレームのアプリ時間が 1,933µs になり underrun が出た（初回だけ）。
  主因は `fpng_open` がアプリ時間の中で出していた長いログ（約 1.6ms）。もともと窓ぎりぎりだったところへ PSRAM の読み出しが足された -> `fio_log` に溜めて開始後に出す
- 試験模様の見た目（モード 2〜4）は、モードを一巡して落ちないことまでしか確かめていない（画面はユーザーに見てもらう）
- 光学・FDD の受け場の共有は、光学ドライブも FDD もつながっていない日だったので、実機の確認が残っている

## 2026-10-17 SRAM の残りの最適化とリファクタリング
**SRAM**: テスト用アプリでの実行時の空きが 1,820 B まで減っていた（ローレゾ面 182KB を開いた状態）。
- `scripts/find_sram_movable.py`: 逆アセンブルから、SRAM の関数のうち「直接の呼び手（bl・b.w・条件つきの分岐・cbz も）がすべてフラッシュの関数か、同じく移せる関数」で、
  「読み込まれるセクションに番地 | 1 の語が無い（関数ポインタ・割り込みの表に無い）」ものを、変わらなくなるまで広げて出す。根は `main`（crt0 が番地で呼ぶ）と `app_time`、
  ずっと回る `app_loop`・`loop_once`・`app_yield`、`__not_in_flash_func` の台帳のものは移さない
  - 初めは 0 個だった: `main` が `boot` と戻らない繰り返し（`app_loop`）を取り込んでいた（`app_loop` を `noinline` にして分けた）、`main` が「番地を取られている」になっていた、
    デバッグ情報のセクションまで番地を探していた、条件つきの分岐（strstr -> two_way_long_needle）を読んでいなかった
- 移したもの（`ld/placement.cmake` の `SGNANO_COLD_FUNCS`、関数の名前でフラッシュへ）: 起動時だけ（`main` `vga_init` `text_init` 時計・電圧・UART・PSRAM・アリーナ・フォントの初期化など）、
  アプリ時間だけ（`app_time` `video_start_frame` `text_refresh_until`）、手で確かめたもの（起動直後のバナー `app_banner` と、そこからだけ・テスト用アプリのキーからだけ呼ぶ
  `vga_print_info` `vga_timing_print_table` `vga_timing_print` `render_print_info` `app_report_start`）と、それらの文字列
- 結果: 静的な SRAM 256,056 -> 245,688 B（-10,368 B）、テスト用アプリの空き 1,820 -> 12,188 B。アプリ時間の最大 297 -> 285µs（遅くならない）。F10 の行き来 8 回で underrun 0
- 外せなかったもの: printf の浮動小数の書式（`_ftoa` `_etoa` と倍精度の足し算、約 3KB）は毎秒の `[run]` 行などで使う。USB の機器をつないだときの関数（`usbpad_mount` 2.9KB・
  `usbmouse_mount`・TinyUSB の列挙）は、つないだときに FB を表示したままフラッシュを走らせることになる（ライン が乱れる）ので、移すならユーザーと決める
- 一度だけ、Ruby の入力にキーが続けて入った順番のあと、テスト用アプリから戻るときに underrun 352・作り直し 2 回を見た。同じ順番・F10 の行き来を繰り返しても 0（積み残しの仲間と見ている）

**リファクタリング**（判定の順と振る舞いは変えない）:
- `filer_key`（CCN 134）を段ごとに: `modal_key`（確かめ・途中の窓）-> `view_key`（一覧の代わりの画面）-> `overlay_key`（重ねる窓・共通のキー）-> `list_key`（一覧）。
  F2 / F3 / F6 / F7 の共通の扱いは `screen_key`、重ねる窓は `show_only` にまとめた。キーの一覧表（`make_keysheet.py`）は目印のコメントの範囲を読むようにし、キーの並びが前と同じことを確かめた
- `filer_app_time`（72）を段ごとに（CD・EP の一覧・長い仕事の結果・画面の受け持ち・一覧の取り込み・描き直し）。コピーと ZMODEM の結果の知らせは `job_done` にまとめた
- ZMODEM（`zm_receive` 60・`zm_send` 62）: 受け手は見出しの種類ごとの関数（状態は `rx_t`）、送り手は起こす・ファイルの頭・流す・終わりの関数（状態は `tx_t`）に。
  取り消しの扱い（`tx_stopped`）と送り直しの位置の扱い（`tx_rewind`）は 1 つずつに。ホスト試験 11 通りで中身が同じ。最大 CCN 21
- 静的解析: cppcheck は誤り 0、警告は基準（`docs/baseline/`）より多い（基準を作ったあとに足した exFAT・NTFS・Ruby などの指摘。今回のリファクタリングで増えたものではない）

## 2026-10-17 静的解析の指摘を片付けた・tick の分周が 0 のまま動く件
- cppcheck の警告を 72 -> 0（基準 `docs/baseline/` と同じ）。主なもの:
  - `src/fs/ntfs.c` の未定義の動作（壊れた・細工された NTFS で起こり得る）: クラスタの大きさの値 0x81..0xE0 で `1u << (256 - 値)` が
    32 以上ずらす、MFT・索引のレコードの大きさの負の値が -32 以下で同じ、データの範囲の位置の差分が 8 バイトのとき `1 << 64` と
    符号つきの左シフトのあふれ、長さが大きいと `len << clus_shift` が 64 ビットで回り込み「2TB を越える」の確かめをすり抜ける。
    どれも先に範囲を確かめて断る形にした。`ntfs_w.inc` の `FS_SEC << clus_shift` は 64 ビットで。順番号・USN の 0 を飛ばす書き方を素直に
  - `scripts/test_fs.py` を UBSan（`-fsanitize=undefined`、見つけたら止める）で組むようにし、壊れた NTFS を 6 通り開く試しを足した
    （直す前のコードでは 5 通りで UBSan が止める）
  - 使っていないメンバー・読まない代入・const を付けられるポインタ（`fclock.c`・`fzm.c`・`fedit.c`・`rbfh.c`・`src/fs/` など）。
    `rbmachine_mrb.c` の範囲外の指摘（`mrb_raise` が戻らないのを解析の道具が知らない）は `& 1` で、`text_get` の未初期化は 0 で埋めて
  - `make_docs.sh`: `third_party`・`build_mruby`（取り込んだもの）と `constParameterCallback`（mruby のメソッドなど、関数ポインタに渡すので型を変えられない）は見ない。
    `rbrun.c` のアセンブラの関数は `cppcheck-suppress-begin`
- **tick の分周が 0**: リセットのあと core0 が `tusb_time_delay_ms_api` から戻らず、UART も止まった。TICKS（0x40108000）の CYCLES が
  6 つとも 0（CTRL は 3）で、0 は 512 として働くので 1µs の tick が 12MHz / 512 = 23kHz（TIMERAWL が約 1/43 の速さ）。
  `configured_freq[clk_ref]` は 12MHz で正しく、SDK の `runtime_init_clocks` は 12 を書くはずなので、0 になった仕組みは未特定
  （続けて `--reset` した 1 回目も 0、その後 7 回は 12）。ウォッチドッグの tick も同じく遅くなるので再起動もしない。
  `main` の始め（`ticks_check`、`clocks_setup` の `sleep_ms` より前）で確かめ、違えば `tick_start` で直してログに出す
- 開始後の経路からフラッシュの関数を呼んでいた所: `filer_work` が毎周 `fzm_work`（ZMODEM、フラッシュ）を呼んでいた。SRAM の印 `fzm_want` を見てから呼ぶ。
  ほかに呼び出しの図で見つかったのは、めったに通らない `ctrl_abort_now`（制御転送の打ち切り）・`usbata_bot_reset`、FAT の書き込みの `w_data_step`、
  `app_yield` から呼ぶ `app_time`（アプリ時間の中なのでよい）

## 2026-10-17 core1 の RTOS 化で見つけたこと
- **pico-sdk 2.2.0 の `multicore_doorbell_claim_unused` は core1 だけで取ると同じ番号を返す**（`multicore_doorbell_claim_under_lock` が core1 の印を
  `doorbell_num + 1` のビットで見ている）。2 つ取ったら両方 7 になった。両コアの分（マスク 3）で取れば別の番号になる（`render.c`）
- **HDD（JMS578）をつないでいると、`flash_swd.sh` の直後の数秒はプローブから読めない**（`check_cores.sh` が `?->?`、`Target not examined yet`）。起動しないのではない。
  5 秒おいてから確かめれば 4/4 で ok。前のファームでも同じ
- **アプリのタスクのスタック**は SCRATCH_X（以前の core1 のスタック、4KB）。core1 の割り込みは 1KB の別のスタック（`core1_msp`）。最高水位は `stack_high_water` が SCRATCH_X で見る
- 静的な SRAM: RTOS を入れ、テスト用アプリをビルドから外して 247,360 B（RTOS の前は 245,688 B）

## 2026-10-23 切り分けの道具（プロファイル・全経過の USB のログ・前の版との比べ）
- **プロファイル** `scripts/mbprof.py [elf] [-n 周期の数]`: M33BEATOS の数える役が 1 秒ごとに残す各タスクの数（走り出した回数・自分で数えた回数・走った割合・状態）を、
  SWD で止めずに読んで表にする（`SPEC_m33beatos.md`）。デッドロック・飢えはこれで見える（USB 99.5%・アプリ 0% で、`tuh_task` が抜けないのが分かった）
- **全経過の USB のログ**: `cmake -B build_usbdiag -DSGNANO_USB_DEBUG=2 -DSGNANO_USB_LOG_BYTES=16384`。RAM のログ（`usblog_keep`、16KB）を SWD で止めずに読み出す
  （作業用の `ulogread.py`）。全経過の段は量が多く、起動から 3 秒で一周する。見張りの生存確認が毎秒ログを埋めるので、列挙を見るなら起動から 3〜10 秒の間に何度か読む
- **ウォッチドッグを切った診断用のビルド**: `-DSGNANO_WATCHDOG_MS=0`（`build_nowdt/`）。止まったまま待たせて、両コアの PC・タスクの状態・ロックの持ち主を読む
- **前の版との比べ**: `git worktree add` で前の版を別のフォルダに組み（`build_mruby` は記号のリンクで共有）、交互に書き込んで同じつなぎ方で起動して比べる。
  条件を 1 つずつ動かす（ソフトの問題か、機器の状態か: 今日は固まった USB メモリ・ドックの LAN の石・タブレットの状態が、それぞれ別の日の版でも同じ形で出た）
- **書き込みの道具が UART の口を開いたまま固まる**ことがある: 機器をつなぎ直したときにプローブも USB の上でつながり直し、`stty` が `usb_kill_urb` の中で止まって殺せない。
  Windows 側で `usbipd detach` / `attach` し直す
- ホストの試しに gcc の引数を足す: `SGNANO_HOST_CFLAGS`（`test_msc2048.py`・`test_fs.py`・`test_part.py`・`test_fat_write.py`）
- `pkill -f` / `pgrep -f` のパターンは、自分のシェルのコマンドの文字列にも合うので、自分ごと止めることがある。番号で止める

## 2026-10-24 止まったときの記録（src/app/crash.c）
- Doom の E1M1 で再起動した（ユーザー報告）。前の起動の終わり方は SRAM の `boot_reason`・`boot_crumb`（`report.c`）を SWD で読めて、ウォッチドッグ（reason 0x1）・
  アプリのループは段階 2（描画の終わりの待ち・usb_lock の取り直し）・USB のタスクは `tuh_task` の中・TinyUSB の包み 0x66（`hcd_edpt_xfer`）の中だった。
  中の待ち（`usbhw_epx_bulk_in`）はウォッチドッグを撫でるので、SDK の HCD の panic か HardFault で止まったと見ている。UART のログを記録していないと panic の文は消える
- **記録を残す**: panic（SDK の `panic()`、CMake の `PICO_PANIC_FUNCTION=sgnano_panic`）・HardFault（両コア、`isr_hardfault` を置き換え。積まれた枠から PC・LR）・
  M33BEATOS の誤り（`mb_port_panic` / `mb_port_fault`）のとき、種類・コア・走っていたタスク・文・PC・LR・CFSR・HFSR・MMFAR・BFAR を
  `__uninitialized_ram` の `crash_keep` に書いて止まる（ウォッチドッグが再起動する）。次の起動で `[boot] ** the previous boot stopped: ...` と出し、
  `crash_last` に写す（SWD で読める）。遠隔コマンド `PANICTEST` で試せる（わざと panic、実機で記録が出るのを確かめた）

## 2026-10-25: Doxygen の docx をやめ、HTML だけに

- **起きたこと**: `refman.docx` が作られなくなった（LibreOffice が「source file could not be loaded」）。`refman.rtf` の括弧が 13 個閉じていなかった。
- **わけ**: Doxygen 1.12 の RTF は言語ごとのコード頁で書く（日本語は 932 = シフト JIS）。シフト JIS に無い字（`µ`・ハングル・アクセントつきの字など。src の 41 ファイル、`µ` が 70 か所）の
  ある行は、行まるごと UTF-8 のバイトを 2 つずつ組にして `\'XX` で書き、組の相手になった ASCII（RTF の閉じ括弧 `}` も）まで字にしてしまう。
- **設定では直らない**: `INPUT_ENCODING = UTF-8` はもとから。`OUTPUT_LANGUAGE` を全部試すと、UTF-8（65001）で書くのは Hindi だけ（見出しがヒンディー語になる）、
  English は 1252 で日本語がすべて化ける。`UTF-8` は言語の値として断られる。
- 崩れた並びを字に戻して書き直す後処理で括弧は閉じ、LibreOffice も読めたが、変換が 50 分を越えても終わらなかった。
- **ユーザー判断で docx をやめた**（`GENERATE_RTF = NO`、`make_docs.sh` の LibreOffice の手順を外した）。API 文書は `build/reports/doxygen/html/index.html`（UTF-8 で字化けなし・呼び出しの図・検索）。
  Doxygen の実行は約 37 分。ほかの報告（SRAM・スタック・複雑度・cppcheck）の docx はそのまま

## 2026-10-31: FFT のアセンブラ化と、QEMU でのアセンブラの試し

- **FFT**（`src/dsp/fft_f32.S`・`fft_f32.c`・`fft_tab.c`、SGX の ABI 1.7・MicroPython の `fft`・CD のスペクトログラムが使う）:
  radix-2²（2 段を 1 回の読み書きに、複素数の掛け算は 3 回 = w2²·x1・w2·x2・w2³·x3）、点は 64 ビットで読み書き、FPU の `VFMA`。
  入力はビット反転の位置へ写しながら（`RBIT`）、作業場は SRAM（`fft_work_get`、取れなければ PSRAM）。回転子は sin(2πk/4096) の 1/4 周期の表（フラッシュ 4KB）を
  呼ぶたびに n/4+1 個だけ作業場の後ろへ間引いて写し、象限は条件付き実行で折り返す。以前の C は毎回 `cosf`/`sinf` で回転子を作っていた。
- 実測（MicroPython の `fft.fft`、1 回あたり µs）: FB を表示した画面で 64 点 373 -> 216、256 点 1,172 -> 505、1,024 点 6,376 -> 2,881、4,096 点 111,903 -> 15,427。
  FB なし（モード 1）で 40 / 124 / 688 / 4,490。4,096 点の内訳（FB なし）は取り込み 1.36ms・段 1.55ms・書き出し 1.41ms（配列が PSRAM なので、取り込み・書き出しは PSRAM の待ちで決まる）。
  FB を表示している間は Python の core1 が表示の取得のたびに待たされるのが主（`render_park_on`）。
- **表の置き場の教訓**: 1 周期の表（16KB）をフラッシュから段の計算で直に読むと、キャッシュの外れで段が 2.5ms（SRAM なら 1.4ms）。SRAM に常駐させると
  ローレゾ面の SRAM が足りず `mode5.sgx` が開けなかった。1/4 周期を作業場へ写す形で段 1.55ms、常駐の SRAM は 0。
- **`scripts/test_dsp_asm.py`**（`test_all.sh` に足した）: QEMU mps2-an505（Cortex-M33）でアセンブラを走らせる（`scripts/qemu_dsp/`）。FFT は numpy と、ローレゾは C の版と比べる。
  セミホスティングの出力は stderr に出ることがあるので合わせて読む。わざと壊した版で NG になることを確かめてある
- GCC 10 には `__builtin_arm_rbit` も `__rbit`（arm_acle.h）の実体も無い。インラインアセンブラで

## 2026-11-01: 全体の静的解析（cppcheck・GCC 14 の -fanalyzer・lizard）

ユーザー指示。SG BASIC（2026-11-01 にファームへ組み込み）が初めて対象に入った。

- **cppcheck**: 警告 204 -> **0**（基準 `docs/baseline/cppcheck.sarif` を作り直した。note は「分岐を数え切れない」の 87 件だけ）。
  - bison / flex の出力（`build/sgbasic_gen`、`#line` で指す `parser.y`・`lexer.l`）は `make_docs.sh` で見ない
  - **`vm_error` / `vm_error_at` に noreturn**（longjmp で戻らない）。誤検知の多く（負の添字・NULL・確保の失敗）がこれで消え、コンパイラにも伝わる
  - 本物: ファームの strtod の代わり（`fw/sgb_fw.c`）が極端な指数で表 `p10[23]` の外を読む、使われない構造体の項目・代入、ほか BASIC の const 113 か所（`-Werror=discarded-qualifiers` で組んで確かめた）。BASIC の外は `render.c` の MPU の属性の書き方・`MB_SIG_IGN` の値の書き方・`stress.c` の変数の置き場
- **GCC 14 の `-fanalyzer`**（`scripts/analyze_gcc.sh`）: 組み立てが止まっていた所が 2 つ（GCC 14 は宣言の無い関数の呼び出しを誤りにする）:
  - **bison の `parser.c` が `sgb_malloc` を宣言なしで呼んでいた**（`malloc` の読み替え。GCC 10 の警告は `-w` で消えていた）-> `fw/sgb_fw.h` に宣言
  - **Doom の `dg_sound.c` が `M_snprintf`・`M_StringCopy` を宣言なしで**（`m_misc.h` を読む）
  - 本物の指摘: **NTFS の書き込みで、索引の根が読めない壊れたレコードだと NULL を読む**（`ntfs_w.inc`、誤りで返す）。ほかの解析器の指摘（`fstr.c`・`ime.c`・`usbkbd.c` の switch の表・`sgx.c` の `S`）は道筋を見て誤検知（`room_begin` には念のため守りを 1 行）。`-Wformat-truncation` 13 件は画面の欄に収めるためにわざと切っている所
  - GCC 14 で組むと、`isofs.c` の `begin` が確保の関数を直接呼ぶ形になり SRAM の配置の検査が 2 件落ちる（インライン展開の違い。本番の GCC 10 では通る）。解析の組み立て（`build_analyze`）は最後のリンクで止まるが、SARIF は全部出る
- **lizard**: 組み立てた物（`*/build/*`）を数えないようにした。上位は振り分けの大きな switch（`exec_op` 284・`machine_dispatch` 175 など）
- 確かめ: BASIC のホストの試験・R02 との命令の照合（57 本）・ASan、`test_fs.py`、実機で Machine の 3 言語の照合 62 行一致・mode5 / mode7

## 2026-11-01 書き込みが消す段で時間切れになる

`flash_swd.sh` が「timed out while waiting for target halted / Failed to call ROM function batch / failed erasing sectors」で 5 回続けて失敗した
（`--rescue` してからでも）。`ADAPTER_SPEED=1000`（既定 5000）にしたら 1 回で通った。続くときはまず速さを下げる

## 2026-11-03 静的解析（cppcheck の指摘を片付けた）

- cppcheck: `ninja reports` の `sarif diff` が警告 0（基準 `docs/baseline/cppcheck.sarif` と同じ）。直した主なもの:
  - `sh_cmds.c` の連続代入（`a = *p, b = *p`）・`sh_edit.c` の const / 変数の範囲 / `c` の影・`sh_lang.c` の常に真の条件・
    `sh_child.c` の const 引数・`sh_mem.c` / `sh_main.c` / `sh_edit.c` の const ポインタ・`sh_term.c` の重複条件と `rep` の範囲・
    `apps/more` の `'\r'`（`SGX_KEY_ENTER` と同じ）・`rbrun.c` の `av` の初期化・`sysdisk.c` の const ポインタ
  - `sys_dir[260]` をやめて `rbfh_cwd()` に（SRAM も 260 B 減った）
- GCC 14 の `-fanalyzer`（`scripts/analyze_gcc.sh`）: 組み立ては既知の `check_sram_funcs.py` 2 件（`isofs.c` の `begin`）で止まるが SARIF は出る。
  自前コードの新しい指摘は無し。残る 27 件は既知の誤検知（`fstr.c`・`ime.c`・`sgx.c` の `S`）と、画面の欄に収めるための `-Wformat-truncation`
  （意図的な切り詰め）と SDK / third_party のもの。（2 件は 2026-11-19 に解消。下の節）

## 2026-11-19: GCC 14 の SRAM 検査 2 件を直した（積み残し #66 の (1)）

- **落ちていた 2 件**（GCC 14.2.1、`build14`）: `begin -> app_alloc` と `begin -> app_free`。
  `src/input/isofs.c` の static な `begin` が、`src/app/crash.c` の `__not_in_flash_func(begin)` と**同名**なのが原因。
  `check_sram_funcs.py` は関数を名前で集める（`want`）ので、GCC 10 が `begin.part.0` に分けるのに対し GCC 14 は `begin` のまま残すと、
  isofs の（熱くない）確保が「熱い経路の確保」として見える。関数の置き場は変えていない。
- **直し方**: `isofs.c` の `begin` を **`isofs_begin` に改名**（`png.c` の `feed` -> `inflate_feed` と同じ理由。2026-11-07 の節）。
  `noinline` を付けると GCC 10 でも記号が残って**両方で落ちる**ので採らない。確保の関数を SRAM に置く案も、置き場の決まり（`ld/placement.cmake`）に反する。
- **確かめ**: GCC 14 と GCC 10.3.1 の両方で `check_sram_funcs.py` が `OK`（対象 109 関数）。`check_music_ovl.py` も両方 OK。
  ホスト試験は `test_isofs.py`（Joliet あり・なし）・`test_vmem.py`・`test_fs_util.py`・`test_fs.py`・`test_part.py`・`test_msc2048.py` が OK。

### GCC 14 で SRAM を測る手順（実機を使わない所まで）

GCC 10.3.1 は `/usr/bin/arm-none-eabi-gcc`、GCC 14.2.1 は
`$HOME/toolchains/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin`。**別の build ディレクトリ**を使う。
`build_mruby` は 2026-11-19 の時点では GCC 10 で組んだものを共有してよい（コードはフラッシュなので SRAM の比較には効かない。
本番を切り替えるときは (4) のとおり組み直す）。

```
cmake -S . -B build10 -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -Dpicotool_DIR=$PWD/build/_deps/picotool
cmake -S . -B build14 -G Ninja -DCMAKE_BUILD_TYPE=Release \
      -DPICO_TOOLCHAIN_PATH=$HOME/toolchains/arm-gnu-toolchain-14.2.rel1-x86_64-arm-none-eabi/bin \
      -Dpicotool_DIR=$PWD/build/_deps/picotool
cmake --build build10 -j4 && cmake --build build14 -j4
python3 scripts/sram_report.py build14/sgnano.elf.map -o build14/reports/sram.md
python3 scripts/check_sram_funcs.py build10/sgnano.elf --src src
python3 scripts/check_sram_funcs.py build14/sgnano.elf --src src
```

- **2026-11-19 の実測**（`-O3`、既定の `copy_to_ram` + `SGNANO_STR_IN_FLASH`）:

  | | GCC 10.3.1 | GCC 14.2.1 | 差 |
  |---|---:|---:|---:|
  | RAM 合計 | 341,124 B | **353,268 B** | **+12,144 B** |
  | RAM 残り | 183,164 B | **171,020 B** | -12,144 B |
  | うち貸せる VGM のオーバーレイ | 56,075 B | 59,751 B | +3,676 B |
  | `.text` | 170,142 B | 181,078 B | +10,936 B |
  | `.rodata`（RAM） | 18,857 B | 18,884 B | +27 B |
  | `.data` | 27,547 B | 28,400 B | +853 B |
  | `.bss` | 98,362 B | 98,671 B | +309 B |

  2026-09-27 の比較では +12 B だったが、いまの木では **+12 KB**（GCC 14 がインライン化を控え、`.text` が増えた）。
  残りは 171 KB あり、リンクは通る。**ローレゾ面が取れるかは実機で確かめること**（下の残り）。
- **マージ後の再測（2026-11-19、music75 + audioasm + gcc14）**:

  | | GCC 10.3.1 | GCC 14.2.1 | 差 |
  |---|---:|---:|---:|
  | RAM 合計 | **331,912 B** | **343,540 B** | **+11,628 B** |
  | RAM 残り | 192,376 B | 180,748 B | -11,628 B |
  | うち貸せる VGM のオーバーレイ | 56,075 B | 59,751 B | +3,676 B |
  | 書き込む像 | 4,223,444 B | 4,214,900 B | -8,544 B |

  `check_sram_funcs.py` は GCC 10 / 14 とも OK（対象 110 関数）、`check_music_ovl.py` も両方 OK。
  **本番は GCC 10.3.1 のまま**（2026-11-19 ユーザー判断）。

### GCC 14 への移行方針（2026-11-19 ユーザー判断）

- GCC 14 でビルドを通すための修正（`isofs_begin` への改名、`bitmap8.c` のキャスト、`sndseq.c` の `<stdio.h>`）は
  **本番の木に入れてよい**。
- ただし **本番のコンパイラは GCC 10.3.1 のまま**。GCC 14 は比較用の `build14` だけ。
- **リリースのたびに** GCC 10 / 14 の両方を組み、`check_sram_funcs.py`・`check_music_ovl.py`・
  `sram_report.py` の RAM 合計と VGM オーバーレイを記録する。差が縮んだか、実機のローレゾ面・`pair_max`・
  `underrun`・`fifo_stall` が同等かを比べ、**同等になったら切り替えの時期を決める**。
- 直近の差: RAM 331,912 B -> 343,540 B（+11,628 B、うち VGM オーバーレイ +3,676 B）。
  主な増加は GCC 14 がインライン化を控えることによる `.text` の増加。
- **GCC 14 のビルドを塞いでいた別の 2 件も直した**（#66 の (1) とは別。2026-11-19）:
  1. `src/video/bitmap8.c:151` の `B_cached ? uncached_ptr(B) : B` が `uint8_t *` と `bm8_t *` の混ざった条件式だった。
     GCC 14 は `-Wincompatible-pointer-types` を既定で誤りにする。`(uint8_t *)B` で型をそろえた（意味は変えない）。
  2. `src/audio/sndseq.c` の `printf` が `<stdio.h>` を読んでいなかった（GCC 14 は暗黙の宣言を誤りにする）。`<stdio.h>` を足した。
  これで **`-Wno-error=incompatible-pointer-types` などの一時しのぎは要らない**。GCC 14.2.1 のまっさらな構成でリンクまで通り、
  `check_sram_funcs.py` も `check_music_ovl.py` も OK（上の実測はこの構成で取り直した）。
- **実機でまだ見ること**（この節の作業では実機を使っていない）: モード 5・3・4 でローレゾ面が取れるか（`[mem]` の空き）、
  `pair_max`・`underrun`・`fifo_stall`、3 言語の bench、CD 再生と ZMODEM、`libmruby.a`・MicroPython・SGX のアプリの組み直し。

## 2026-11-06 アリーナ（vmem / pmem）の排他

- 精査で、`vmem_*` / `pmem_*` に排他が無いのを見つけた。入口（`AR_API` の各関数・動かせるブロックの登録の口・コンパクションの本体）を、1 つの
  再入できるミューテックス `vmem`（M33BEATOS の、優先度を貸す）で囲む（`src/mem/vmem.c` の `ar_lock`）
- 囲むのは core1 のタスクから呼んだときだけ。core0・割り込みの中・PRIMASK で止めた中・RTOS が始まる前は素通し（`mb_self()` は core1 のいまのタスクを返すので、
  core0 から使うと別のタスクを持ち主にしてしまう）。BASEPRI で止めた中では `mb_mutex_lock` が `MB_ERR_ISR` で戻るので囲まない
- **割り込みを止めた中からアリーナを呼ばない**（素通しになる）。`sgx.c` の `a_mem_info` はこのために `mb_lock` をやめた
- コンパクションは、ほかのタスクが安全点で止まるのを待つ間（最大 300ms）だけロックを外す（持ったまま待つと、確保の途中のタスクが安全点に来られず打ち切りになる）。
  動いた知らせ（ファイラーの `list_buf_moved` -> `app_move`）は待たないので、ロックの中で呼んでよい
- SRAM は +24 B（ミューテックス）。`scripts/test_vmem.py` は通る（ホストでは囲まない）
- アプリの作業領域の記録の表（`appmem.c` の `app_blk`）も同じロックで囲む（`vmem_lock_take` / `vmem_lock_give`）。空きの欄を探してから確保して書くまでの間に、別のタスクが同じ欄を使うことがあった

## 2026-11-07: SRAM の洗い出しと移設（アリーナ +29KB、ファイラーの「一覧のためのメモリが足りません」）

ファイラーで「一覧のためのメモリが足りません」が出た。アリーナの一覧（遠隔コマンド `MEM`）では、空きは 50.7KB あるのに
`msc512 bounce`（4KB）が真ん中に挟まって 35.8KB と 14.9KB に割れ、ボリュームの置き場（`fs volume`・`fs record`・`fs bounce`・`fs name`、
1 つ 10.7KB）が奥にあった。コンパクションが動かせるのはファイラーの一覧の 3 つ（`vmem_move_register` しているもの）だけで、
ほかは abort になる。ユーザー判断で次の 5 つを入れた。

| 変更 | 中身 | 効き目 |
|---|---|---|
| `msc512 bounce` を上の端から | `msc512.c` の `app_alloc` -> `app_alloc_high` | 空きの割れが消えた（ファイラーの一覧を持ったまま 1 つながり 60,960 B） |
| fs の `rec`・`name` を PSRAM へ | `fscore.c`。`fs_io_cb`（USB の完了の受け口）が書くのは `fsvol_t` の印だけ。`rec`・`name` はアプリ時間の `fs_poll` と、関所の中の rbfs が CPU で触るだけ。書き込みで USB に渡しても msc512 が SRAM の受け場で区切って写す | 1 ボリューム 4.8KB（exFAT を開いたままで SRAM の空き 1 つながり 55,096 B。前は 14.9KB が最大） |
| `fja.c` の訳の表 4 つを `__in_flash` | 窓に出すとき（アプリ時間）だけ引く。文字列はもとからフラッシュ。`make_locale.py` の読み取りも合わせた | .rodata 2KB |
| シーケンサー `sndseq.c` をフラッシュへ | `SGNANO_FLASH_FILES`。FB を出したままアプリ時間の外で鳴るのは関所（`render_park_on`）の中だけで、曲のデータはもとから PSRAM | .text 20KB |
| PNG の解読 `png.c` と `fpng.c` の `rd`・`on_row`・`put_row` をフラッシュへ | 関所の中だけで呼ばれる。`fpng.c` の読み出しの受け口 `s_start`・`s_data`・`s_end` と、関所を立てる前に走る `fpng_work`・`setup` は SRAM のまま。名前がありふれているので `*fpng.c.o(.text.rd ...)` と .o を限って書いた | .text 9KB |

組み立てのアリーナ 161,440 -> 190,652 B（+29.2KB）。

- **`check_sram_funcs.py` は関数を名前で探す**。`png.c` の static な `feed` を移したら、`uartcon.c` の `__not_in_flash_func(feed)`
  （インライン化されて記号が無い）と取り違えて「SRAM にいない」と落ちた。`png.c` の側を `inflate_feed` に改名した。
- 実機の測り比べ（同じ 1,661,158 バイトの PNG、1344x896 -> 640x427、FB を出したまま）: PNG を SRAM に置くと 9.33 / 9.35 秒、
  フラッシュに置くと 10.56 / 10.53 秒（+13%）。ユーザー判断でフラッシュのまま。
- シーケンサーの起きる遅れ（`seq_lag_max_us` / `seq_lag_over2ms` / `seq_lag_count`、止めずに `mdw` で読む。`sndseq.c` に足した）:
  `S:/testapp/mode2.rb`（FB を出したまま `WTF4CH.mid`）30 秒で、SRAM の版は最大 10µs、フラッシュの版は最大 387µs。
  どちらも 2ms を超えたのは 0 回（約 500 回中）、音の `fifo_stall` 0、ユーザーも聴いて良好。
- ホスト試験: test_png・test_fs・test_sound・test_sysdisk・test_msc2048・test_part・test_fat_write・test_vmem が OK
  （`scripts/host_part/main.c` に `app_alloc_high` のスタブを足した）。
- 残りの候補（今回は見送り）: SRAM の区画の表を 64 個に分ける（2.5KB）、`audio wave` を 4 ボイスぶんに（0.5KB）、
  `usbpad_mount`（2.9KB）、`fcdviz_tables`（1KB）、`audio streams` 16KB を開いたときだけ取る（4KB 整列が取れない恐れ）。

## 2026-11-10: オーディオの環の遅延確保と、冷たい `.text` のフラッシュ移設

mplay の OGG でテキスト面とスペクトログラムを両立させるため、SRAM を空けた。

- **オーディオの環**: これまで 4 ボイス分 32KB を `audio_init` で固定確保していた。voice 0 だけ先に 8KB を取り、
  ほかのボイスは `audio_stream_start_voice` が使うときに 8KB ずつ取る（`VMEM_FIXED`、8KB 整列）。
  mplay は voice 0 だけなので、実行時の空きが **+24,576 B**。CD や SGX が複数ボイスを使うときは、使う分だけ取る
  （取れなければそのボイスは鳴らない。従来は 4 本まとめて取れなければ音全体が無効だった）。
- **`.text`**: 199,334 -> **185,194 B（-14,140 B）**。`.rodata` も 23,333 -> 22,377 B（-956 B）。
  静的なアリーナの空きは 140,492 -> **155,852 B（+15,360 B）**。移したもの:
  | 何を | 大きさ | なぜよいか |
  |---|---:|---|
  | `filer/fvgm.c` 全体 | 3,660 B | VGM の再生中は FB を隠す（`vga_set_fb_visible(false)`）。読み込みタスクも同じ |
  | `filer/fdel.c` 全体 | 2,596 B | ファイラー（テキスト面）のアプリ時間だけ。USB 完了の受け口は `__not_in_flash_func` で SRAM のまま |
  | `filer/frender.c` 全体 | 2,300 B | WAV 書き出しの窓。ファイラーのアプリ時間だけ |
  | `filer/kbdcfg.c` 全体 | 252 B | 起動時・設定のときだけ |
  | VGA のモード切替・診断（`load_pio_programs` `vga_set_timing` `vga_set_mode` `vga_set_blank` `vga_recover` `vga_print_state` `vga_stop` `vga_start`） | 2,128 B | 表示を止めてから走る。`display_start_c0` / `display_stop_c0` は `vga_core0_service`（SRAM）から呼ぶので残す |
  | `video/vga_pio_gen.c` 全体 | 1,032 B | モード切替のときだけ |
  | `video/timing.c` の冷たい 4 関数（`check_pio` `find` `check_render` `freq_name`） | 944 B | モード切替・診断だけ。`vga_timing_current` は熱いので残す |
  | `video_reset` `video_print_state` | 456 B | モード切替・診断だけ。`refresh_stop` は毎フレーム呼ぶので残す |
  | `bm8_open` `bm8_close` `bm8_palette_default` `bm8_set_palette` `bm8_get_palette` `bm8_enable` | 772 B | モード切替・色の設定だけ。`bm8_line` / `bm8_flush` / `bm8_wrap_set` は SRAM |
- 残りの `.text` 候補は USB のマウント・セットアップ（`usbmsc` の `inquiry_done` 1.6KB、`usbfat` の MBR/GPT/VBR 1.5KB、
  `usbufi` の TOC/INQUIRY 約 4KB）。ただし、FB を出したまま機器を挿したときにフラッシュを走らせることになるので、
  ユーザーと決めてから。USB キーボード・マウス・ゲームパッド（`usbhost.c` / `usbmouse.c` / `usbpad.c`）は 2026-11-03 の
  ユーザー指示どおり SRAM のまま。
- **テキスト面（2026-11-10、続き）**: mplay 用の小さい面（25 行・グリフ 19 行）を足した。`ch`/`at` は PSRAM、
  表示用の `rat`（下位 13bit）とグリフだけ SRAM。小さい面は約 28.8KB（前は 53.1KB、-24KB）、大きい面（30 行）も
  `ch`/`at` を PSRAM へ置いて約 43.7KB（-9.4KB）。`.text` は text.c の変更で +380 B ほど（185,182 -> 185,562 B）、
  `.rodata` +260 B。mplay 実行中の空きは計算上 **約 68.8KB**、64KB ビットマップを引いて約 4.7KB の余裕。
  ビットマップはテキスト面を開いた直後（ファイルの読み出し・FFT より前）に取るので、64KB の連続した空きがある。
  実機（ABI 4.12）の `MEM`: アリーナ 156,864 B、text plane small 28,794 B、bitmap 64,028 B、
  file read chunk 16,388 B、sgx sram 3,592 B、msc512 bounce 4,100 B、audio stream 8,192 B、vga ring 20,480 B、
  free 4,734 B（largest 4,720 B）。`[mplay] bitmap ... (SRAM)` を確認。
  ホスト試験は `test_text_attr.py` と `test_edit.py` が通る。

## 2026-11-13: SRAM 不足 — ストレージの作業場の先取りと、VGM の合成のオーバーレイ

- 症状: 標準の負荷試験 `stress_sgx.sh` が「could not set mode 3 (not enough memory for the text plane)」で FAIL（11/05 の PASS のあと、
  MIDI・GPIO・ADC・音楽の口で SRAM が増えた）。ほかにも、エディタが開かない（読み込みの環 32KB のあとの FAT の名前の作業場 2.2KB が
  取れず黙って失敗。色分けの日に直した）、testapp の mode3〜5 が開けない、が出ていた。
- **ユーザー指示**: 負荷試験の目的は「CPU 負荷が高い状態で USB MSC の操作が正しく行われるか・遅くなる要因が無いか・ほかへ影響を
  出さないか」。**限界までストレージ以外がメモリを確保した状態でストレージが使えることが目標。削るより、ストレージのメモリの
  使い方を変える方向で**。途中で「一度リファクタリングしてみましょうか」→ 的は「VGM の合成を必要時だけ SRAM へ」（ユーザーが選んだ）。
- (1) 機能を削らない移設: mbedTLS の AES の表を定数に（`MBEDTLS_AES_ROM_TABLES`、.bss 8.7KB）、YM2608 のリズムの ROM 8KB をフラッシュへ
  （読む関数は SRAM のまま）、アリーナの区画の表を SRAM 128 / PSRAM 192 に分けた（APPMEM_MAX 96 が SRAM で埋まっても足りる。2.5KB）。
- (2) ストレージの作業場: SRAM でなければならないもの（USB の完了の受け口が触る・フラッシュを書く間に読む）は起動時に上の端から取って
  返さない: FAT の名前・一覧（`usbfat_reserve`、4KB。`nw_t` と `list_work_t` が入ることを `_Static_assert`）、CD・フロッピーの受け場
  （`usbufi_reserve`、4KB）、区画の走査（`usbpart_reserve`、512 B）、S: の書き溜め（`sysdisk_reserve`、4KB）。msc512 の 4KB は 11/09 から。
  速さのためのものは SRAM が無ければ PSRAM: ビュアー・エディタの読み込みの環（`fload.c`、受け口からは `render_qmi_copy`）、コピーの受け場
  （`fcopy.c`、下の msc512 / usbufi が SRAM の受け場で区切る）。コピーの段取りの一覧は取れなければファイラーの一覧の置き場を返してもらう。
- (3) **VGM の合成のオーバーレイ**: `ld/placement.cmake` が SDK の memmap_copy_to_ram.ld の `.text` / `.data` の `*(.text*)` /
  `*(.rodata*)` から 7 つのファイル（third_party/ymfm/src と vgm_engine / extra / extra2 / pcm / rf5c / wav / ymfm.cpp）を外し、`.bss` の後ろに
  `.music_ovl`（`> RAM AT> FLASH`、起動時には写さない）を置く。冷たい半分（開く・書く・閉じる…）は前から `_music_cold_pats` でフラッシュ。
  アリーナは `__music_ovl_start__` から始め、その範囲を **貸せる区画**（`vmem_lend_setup`）にする: ふだんは使用中の区画
  `music engine (idle, lendable)`、ほかの確保が空き不足で失敗したときだけ空きに戻して貸す（`lend_borrow`、`[mem] lending ...` を出す）。
  借り手が返して範囲がまるごと空いたら貸せる区画へ戻す。music.c は VGM を開く前と WAV の書き出しの前に `vmem_lend_claim` で取り戻して
  フラッシュから写し（52.6KB、DSB / ISB）、片づけの最後に `vmem_lend_release`。取り戻せなければ `no SRAM for the VGM engine`。
  外から入る所は `scripts/check_music_ovl.py`（bl / b.w と長い分岐の中継、データの表の関数ポインタ）で洗い出し、ビルドのたびに走らせる。
  初めの洗い出しで、起動時の `music_cfg_init` と書き出しのあとの `music_render_error` がオーバーレイの関数（`vgm_*_pct`・`vgm_wav_error`）を
  呼んでいたので、フラッシュへ移した。`scripts/sram_report.py` はオーバーレイと .heap をアリーナに数える（188,606 B、うち 52,302 B）。
- 結果（実機）: アリーナ 115,896 -> 188,576 B。モード 3 が開く（mode3_mp3 で確かめた）。mode1_vgm・mode2_vgm はオーバーレイを取り戻して鳴る。
  遠隔コマンド `SRAMHOG ON`（アリーナの空きを全部取る。プログラムが走っていても受ける）を負荷試験の 4 秒目に掛け、**SRAM の空き 60 B
  （最大 24 B）で PASS**（往復 77 回・9,856KB・誤り 0。取らないときも 77 回 = 遅くならない。FAT の書き込みのクラスタの並びは PSRAM へ逃げた）。
- 残り: モード 3〜5 と VGM を同時に使うもの（mode3_vgm・mode5_vgm）は、ローレゾ面が区画を借りるので VGM を鳴らせない（テキスト 43.7 +
  ローレゾ約 45 + VGM 52.6 + ストレージ 17 + 固定 34.6 = 約 193KB、アリーナ 188.6KB）。エラーで返り、落ちない。
- ホスト試験: `test_vmem.py` に貸せる区画（idle・取り戻し・満杯で貸す・返したら戻る・入らなければ貸さない）。
- **【追記・同じ日】OPL 系を別の区画に分けた**（ユーザー判断: 残り約 5KB を埋める）。OPL 系の熱い関数は 10.7KB。リンカの台本は節の名前では
  除けない（ファイルでしか除けない）ので、OPL のつなぎを `vgm_ymfm.cpp` から `vgm_ymfm_opl.cpp` へ分け、`ymfm_opl.cpp` と合わせて
  `.music_ovl_opl`（本体のすぐ後ろ。本体の区画の末尾に見張りの語の 32 B を空ける）に置いた。アリーナは貸せる区画を 2 つ持ち（0 本体・1 OPL）、
  貸すときは OPL から 1 つずつ（`lend_borrow`）。music.c は曲の頭（.vgz は tinfl で頭 256 B だけ展開）に YM3812 / YM3526 / YMF262 の
  周波数があるときだけ OPL の区画を取り戻す（`vgm_head_has_opl`、エンジンの chips_open と同じ欄と頭の終わり。読めなければ念のため写す）。
  WAV の書き出しはファイルの頭 4KB を読んで決める。
- テキスト面を上の端から取る（`text.c`、`VMEM_PLANE_HIGH`）: アリーナの下の端に 2 つの区画があるので、テキスト面が下に居ると OPL の区画の
  隣はテキスト面になり、借りても空きと繋がらない。上に置くと OPL の区画がファイラーの一覧の跡（SGX のときの空き）と隣り合う。
  あわせて音の受け場（`audio.c` の stream / wave）を固定（`VMEM_FIXED`）から上の端（`VMEM_PLANE_HIGH`）へ: 固定の確保は固定の区画の
  すぐ下が空いていないと取れず、テキスト面を上に置いた最初の版は音が出なくなった（"the sound ports are busy"）。
- 結果（実機）: ローレゾ面は貸せる区画を借りずに開く（16KB のパターン・5 本のパレット、残り 2.8KB）。**mode3_vgm・mode5_vgm・mode6_vgm で
  VGM が鳴る**（本体の区画を取り戻し、OPL の区画は貸せるまま）。OPL2 の曲では本体と OPL の両方、OPM の曲では本体だけを取り戻す。
  負荷試験 PASS（往復 76 回・誤り 0）。ホスト試験 `test_vmem.py` は 2 つの区画（後ろから貸す・両方貸す・返したら戻る）。
- 【訂正 2026-11-13】上の「mode3_vgm・mode5_vgm・mode6_vgm で VGM が鳴る」は、ローレゾ面がパターン 16KB（256 タイル）・パレット 5 本の
  最小の形で開いたためだった（3b769ea の「借りずに入る形を先に全部試す」）。テスト用アプリ（4 言語とも、フォントにタイル 0〜255、オブジェクトの
  円の絵にタイル 256〜340）は 32KB を前提にしていて、範囲の外の絵は書き込まれず、**モード 3〜6 のオブジェクトが出なかった**（ユーザー報告。
  こちらの確かめは音とメモリの記録だけで、画面を見ていなかった）。ユーザー判断で、1 周目（借りない）はパターン 32KB・パレット 16 本以上だけを試し、
  入らなければ 2 周目で VGM の区画を借りる（16KB は 2 周目の最後の手段のまま）。必要な大きさは 32KB + マップ 16KB + 作業場 約 10KB + パレット
  16KB ≒ 74KB、SGX のときの普通の空きは約 40KB なので、テキスト面のあるモード 3〜6 で VGM を同時に鳴らすことはできない（エラーで返る）。
  実機での確かめは、他のエージェントの転送が終わってから（ユーザー指示で、この時点では実機に触らない）。
- 【追記 2026-11-13】32KB を最低にしたら jumps_vgm（モード 5、16KB で足りる。背景のタイルは入るだけ置く）が VGM を鳴らせなくなった（ユーザー報告）。
  どちらが要るかはプログラムにしか分からないので、ユーザー判断で「16KB でよい」と言える口を足した: SGX の `set_mode` の印 `SGX_MODE_LR_SMALL`
  （0x800、ABI 5.4。表は同じ）、Ruby `Machine.lowres_small=`、Python `machine.lowres_small`、BASIC `Machine.LowresSmall 1`。どれも
  `screen_lowres_allow_small`（screen.c）か `R.rq_arg` の印で、`rbrun.c` / `screen.c` の 1 周目に 16KB も試す。言語は始めに下ろす（rbrun.c・pyrun.c）。
  jumps.c と jumps_vgm.rb はこれを立てる。既定は 32KB のまま（テスト用アプリなどはそのまま）。

### 2026-11-13（続き）リファクタリング: テキスト面のグリフを行ごとに、ラスタの表を使うときだけ

- ユーザー: 「もう 16KB SRAM が使えれば全部乗るんですよね？リファクタリングをしてみませんか？」。見積もり: 32KB のローレゾ面（パターン 32 + マップ 16 +
  パレット 4 + 作業場 7.4 ≒ 60.7KB）と VGM（本体 41.9KB）を、テキスト面のあるモード 3〜5 で同時に載せるには約 6KB（OPL の曲まで約 17KB）足りない。
  候補 A〜D からユーザーが A（ラスタの表）と B（テキストのグリフ）を選んだ。
- A: `vga_raster` を .bss の配列（6.7KB）から、使い始めたとき（`vga_raster_ensure`）に SRAM のアリーナの上の端から取るポインタに。描画は
  `vga_raster_at` が NULL なら「指定なし」（前から NULL を扱えた）。プログラムの `raster_clear` は中身を 0 に（`vga_raster_reset`）、プログラムの
  始め・終わりの `vga_raster_clear` で返す。ユーザーは PSRAM でよさそうと言ったが、描画の手伝い（core1、QMI に触らない印）は表示の取得の間も走り、
  PSRAM を読むと関所の MPU で止まるので SRAM にした。
- B: グリフのプール（30 行 x 1,280 B = 38.4KB、面を開くときにまとめて取る）をやめ、字のある行だけが展開のとき（アプリ時間、`video_start_frame`）
  上の端から 1,280 B ずつ取る（`glyph_take`）。字の無い行は `text_trim` で返す（ローレゾ面を開く前の rbrun.c / screen.c、`app_sram_reclaim`）。
  描画の熱い経路（`text_overlay_line` が `glyph[row]` を読む）は変えていない。取る・返すのはアプリ時間だけ。取る前に空きの最大を見て、貸せる区画
  （VGM）は借りない。
- 実機で出たこと: (1) ローレゾ面がパレット 64 本まで取り、テキストの下の行が出なかった -> 借りない 1 周目の上の 2 段にテキストの行の分 16KB
  （`RB_LOWRES_TEXT_KEEP`、のちに 20KB = 15 行）も残し、パレットは 16 本まで（screen.c も同じ考え）。(2) 行が取れないたびにセルごとに `text_trim`（30 x 80 を PSRAM から読む）をやり直し、
  アプリ時間を 2 秒はみ出して（`[wdt] slow loop: 2254464 us`）USB のタスクが回れず、負荷試験の書き込みが 60 秒で打ち切られ FAIL ->
  取れなかったら空きの合計が増えるか、テキストを消す（`text_clear` / `text_clear_row`）まで取りに行かない（`glyph_starve`）。(3) VGM の
  スタック 8KB とチップの状態が先に SRAM を取り、テキストの行が 8 行しか取れなかった -> 音楽は SRAM に 24KB 残るときだけ SRAM（`MUSIC_SRAM_KEEP`。16KB では mode5_vgm のテキストが 9 行しか取れなかった）。
- 結果（実機）: アリーナ 188.6KB -> 194.7KB。ファイラーは 30 行とも字が出る（画面の写しで確かめた）。mode3_vgm・mode5_vgm でパターン 32KB・
  16 本のローレゾ面とオブジェクトの絵（タイル 256 の真ん中 0x7F）と VGM が同時に。jumps_vgm も 32KB で開いて VGM が鳴る。負荷試験 PASS x 2（往復 76・75 回）。
- 【追記】実機の調整: (4) 借りない 1 周目でテキスト面のあるモードは、パレットを 16 本まで（段 0〜3 とも。起動の状態で空きが数 KB 揺れ、32・64 本で
  開いてテキストの行が欠けた）、段 3（テキストの分も残さない）を足した。(5) グリフの行は 1 回の展開に 1 度だけ取りに行く（`glyph_pass_fail`）、
  取れなかったら空きの合計が 1 行ぶん増えるまで取りに行かない（負荷試験の読み書きのタスクが確保・解放を繰り返し、空きの合計が小刻みに増えるたび
  に取り直して、また slow loop 2.27 秒で FAIL した）。(6) 音楽の SRAM の余裕は 24KB。
- 最終（実機）: テスト用アプリの mode4/5_vgm・mode5 はローレゾ面 32KB・16 本、テキストの行 15、VGM / MIDI が鳴る（VGM 版は 16 行目が 1 行ぶん
  足りないことがある: 終わりの空き 2.5KB が割れている）。jumps_vgm も 32KB で VGM。負荷試験 PASS x 2（往復 76 回ずつ、fps 59.6、slow loop なし）。

### 2026-11-18 SRAM の断片化: 一覧の名前の置き場を PSRAM へ、ビュアーの索引をファイルの行数に

- きっかけ: exFAT の A: を開くと `fs bounce`（4KB）が取れず、ファイラーが一覧の置き場を返して読み直す。
  読み直した一覧は `smaller buffers (entries 256)` に落ちていた（`MEM` の空きは 6,468 + 13,632 + 40,068 B）。
- 一覧の 3 つの置き場は entries 512 件 = 10,244 B、names 8KB = 8,196 B、order 512 件 = 1,028 B の合計 19,468 B。
  コンパクションで作れた最大の連続空きは 17,740 B だったので、**名前を SRAM に置く限り 512 件には入らない**
  （entries + names = 18,440 B）。取る順番や上端から取るだけでは解決しない。
- 対処: names を `app_alloc_psram` へ（`rbfs.c` の `ruby dir ents` / `ruby dir names` と同じ）。読むのも書くのも
  アプリ時間だけ（一覧の読み込み・並べ替え・描画）。SRAM は entries + order = 11,272 B になり、17,740 B に入る。
- あわせて: 一覧の確保が失敗したとき、段を落とす前に 1 回だけ `vmem_compact_request`（求めるのは合計ではなく
  1 つずつの最大。合計を求めると必ず abort した）。ビュアーの `text syntax line`（516 B）は PSRAM へ
  （貸せる音楽の区画の中に取られて区画を分断しない）。
- 実機（`alpha2-dev+g8da980a`、ファイラー Rev01.130）: `MEM` は `filer entries` 10,244 B（SRAM）・
  `filer order` 1,028 B（SRAM）・`filer names` 8,192 B（PSRAM）。起動ログに `fs bounce` の失敗・`compact`・
  `smaller buffers` は出ない。一覧の写し（900 KB）と、29 バイトのファイルをビュアーで開いた写し（900 KB、
  `text index` 120 B・`text syntax` 30 B・`text syntax line` 512 B は PSRAM）を確認。
- 残り: SRAM の空きがさらに細かい場合（`fs bounce` 4KB が取れない）は、従来どおり一覧を返して読み直す道で処理する。

### 2026-11-18 同じ区画の exFAT / NTFS の大きいコピー（#80）

- 症状: 同じ exFAT の C: の中で 8,671,566 B を COPY すると、約 2.3 秒で
  `could not copy bigcopy3.bin: read error (partial: ~sgXXXXX.tmp)`。`[fcopy] source fs msc=0, destination msc=0, same=1`。
- 原因: 同じ区画では `C.dvol = fs_vol(0)`（読み出し元と同じ `fsvol_t`）になり、PSRAM の最大空きに入らないので
  `C.chunked`（1MB の環で読み書きを交互に）を選んでいた。環がいっぱいになって `C_START` から `start_dst()` を呼ぶ時点で、
  読み出しのストリームが同じボリュームを `OP_STREAM` のまま使っているため `fs_write` の `begin()` が断り、
  `fsrc_cancel()` で `src_ok = false` になった結果が「read error」として出ていた（`C_RUN` は `!C.src_ok` を先に見る）。
- 直し: `fcopy_start` で `same_part`（`v0->msc == dst->idx && v0->part_lba == dst->plba`）を見て、PSRAM に入らない大きさは
  `C.side = true` にする。side は先に `fs_extents` で置き場の一覧を取り（この時点でボリュームは `OP_NONE` に戻る）、
  書き手がデータを要るたびに `usbfat_raw_read` で元のセクタを直読みする。読み出しは書き手の `pull` の中だけで始め、
  fs の書き込みの転送中は `pull` が呼ばれないので、同じ機器への転送が重ならない（`msc512` が直列化する）。別区画（宛先が `fs_vol(1)` など）の `chunked` は変えない。
- あわせて: `start_dst()` が断ったとき `[fcopy] could not start writing: op=... busy=... err=...` を出し、
  `C_RUN` で書き始めに失敗したときは「read error」ではなく `C.why` を返す。成功時は結果（CRC32 付き）を
  `[fcopy] copied ...` としてログへ出す（遠隔の COPY は結果の文を捨てていた）。
- 実機（`alpha2-dev+g17f0615`、ファイラー Rev01.132、PSRAM の最大空き 3,612,288 B）:
  - 8,671,566 B の C: -> C: を 3 回。毎回 `CRC32 f0d93f56`、約 31 秒（286〜289 KB/s）。
  - 読み戻し（`bigcopy4.bin` -> `bigcopy5.bin`）も `f0d93f56` で一致。
  - 4,194,304 B（8.3MB を SPLIT した .001）も `CRC32 72869964`、読み戻しも一致（14〜18 秒）。
  - C: -> B:（同じ機器の別区画、FAT32）と C: -> A:（別機器の exFAT）も 282,958 B を `39aefd29` で一致。
  - `MEM` は `filer names` 8,192 B（PSRAM）、`fs cache` 2,097,152 B、PSRAM の空き 3,700,916 B（最大 3,612,288 B）。
- 残り: 同じ機器の別区画（exFAT/NTFS どうし）の `chunked` は従来のまま（2026-10-18・11-05 の詰まりの記録がある）。
  今回は同じ区画だけを side にした。

## 2026-11-18〜19 作業中の変更と検証状況（昨日の変更分と、日付が変わってからの診断）

α2 の作業ツリーと別ブランチで進めている変更。**未検証・未マージのものも含む**。

### メインの作業ツリー（未コミット）

- **アプリのタスクのスタック**: **4KB の SRAM（SCRATCH_X）のまま**。PSRAM のキャッシュ窓 16KB は NTFS の `nw_insert` の
  UsageFault / STKOF を消したが、LAN + HDD でループが 450〜550ms に遅くなり約 40 秒でウォッチドッグ再起動したため撤回。
  4KB に戻すと LAN + HDD で 90 秒間安定（`docs/notes/usb.md`）。
- **NTFS のスタック削減**: `nw_t` に作業場（`fn[576]`・`si[72]`・`tmp[640]`・`offs[256]`）を移した。`-fstack-usage` は
  `nw_insert` **1,800 → 128B**、`nt_delete_step` **712 → 88B**、`nt_rename_step` **680 → インライン化**。書き込み経路の
  最大は `nt_write_step` の 152B。`nw_t` は 46,296B（+1,800B）で、足りなければ PSRAM（`docs/notes/storage.md`）。
- **NTFS の書き込みをファイラーのタスクへ（実機で撤回）**: `fs_poll()` / `fcopy_app_time()` を `filer_task_is_self()` のときだけ
  回す版を作ったが、`fs_poll()` は一覧・読み出しも進めるため、アプリのタスクから走る遠隔の `LIST` / `STAT` が exFAT / NTFS で
  30 秒待って `Input/output error` になった。スタック削減で書き込み経路が 152B まで下がったので、**`fs_poll()` は
  アプリのタスクで回す形に戻した**。**実機確認済み**: LAN + HDD の 60 秒待機と、C:→D:・C:→H:（連続 2 回）・
  D:→C:・H:→D: の 8.4MB（CRC32 `f0d93f56`）で再起動なし。速度は 200〜219 KB/s。
- **C（#77・8.4MB 超）の実機確認（2026-11-19）**: NTFS の REN、フォルダ単位コピー（`C:/sgtree` → `D:/`、3/3、8,980KB、
  46 秒）、`JOIN` の 16.8MB（C:→D: 217 KB/s、C:→H: 206 KB/s、読み戻し 221 KB/s、CRC32 `642fc21c`）、
  8.4MB の C:→D: を 10 回連続（10/10、213〜218 KB/s、再起動 0）、exFAT→exFAT（C:→C: 250 KB/s、C:→H: 200 KB/s、
  H:→C: 読み戻し 206 KB/s、すべて `f0d93f56`）。詳細は `docs/notes/storage.md`。
- **冷たい 7 関数をフラッシュへ**: `usbpad_mount`・`usbmouse_mount`・`inquiry_done`・`w_dir_scanned`・
  `done_read_format_cap`・`done_read_toc`・`hcd_device_close`。`ld/placement.cmake` の `SGNANO_COLD_FUNCS`。
  音楽のオーバーレイの開始番地が約 11.7KB 下がり、`check_sram_funcs.py` は OK。
- **LAN の送受信バッファ**: 起動時に SRAM へ先に確保する `ecm_reserve()`（RX 4KB + TX 1.5KB x 4）。SRAM が足りないときは
  PSRAM のキャッシュ窓へ回すフォールバック。**LAN + HDD の再起動は、PSRAM 16KB のアプリスタックが原因だった**。
  4KB に戻し、`fs_poll()` をアプリのタスクで回す形で解決（`docs/notes/usb.md` の 2026-11-19）。
- **ウォッチドッグの撫で直し**: `usb_lock()` の待ちで撫でる版は、ロックが本当に詰まったときに再起動を
  隠すので撤去した。`msc512` の完了と `fs_poll` の各段の撫で直しは残した（長い転送・多段の書き込みの安全策）。
- **足あと（診断、2026-11-19 に撤去）**: `src/net/ecm.c` の LAN の段階を scratch0 の 0x30〜0x3B、`src/filer/ftask.c` の
  ファイラーのアプリ時間を 0x40/0x41 に記録した。原因（PSRAM 16KB のアプリスタック）が分かったので撤去した。
- `docs/notes/usb.md` / `docs/notes/storage.md` に 2026-11-19 の調査を追記済み。

### 別ブランチ（マージ待ち）

- `fix/music75`（#75）: **マージ済み（1a0ad34）・実機確認済み（2026-11-19）**。MP3 のフレームシーク、MP3 / OGG の長さをヘッダから、3 言語の API 文書、`A:/SGATEST` の参照除去。
  実機は `WTF4CH.mp3` 45,324ms・`noise_10s.ogg` 10,000ms、MP3 シーク 22,662→23,214ms、OGG シーク 5,000ms は約 3 秒で着地。
  `docs/notes/audio.md`・`docs/machine_api.md` を更新済み。
- `fix/gcc14`（#66）: **マージ済み（eb2ca35）**。`isofs_begin` への改名、`bitmap8.c` のキャスト、`sndseq.c` の `<stdio.h>`。
  GCC 10 / 14 とも `check_sram_funcs.py`・`check_music_ovl.py` が OK。**本番は GCC 10.3.1 のまま**
  （RAM 331,912 B / GCC 14 は 343,540 B、差 +11,628 B）。
- `fix/ymfm76`（#76）: `compute_volume` / `output_4op` の asm。C とビット一致（約 102 万件・実チップ）。
  QEMU の命令数は C より多い（+43.8% / +90.6%）。**実機の VGM でも load 34→115% / 48→117%、underruns 2→657 / 1→637 で
  改善なし。採用しない**（ブランチ a105ce7 は残す）。
- `fix/audioasm`: **マージ済み（262f39f）・実機確認済み（2026-11-19、ヘッドホン）**。
  `snd_tick_isr` 1,292 → 668B、`audio_poll_fifo` 508 → 156B。C と 32 ビットトレース一致（1,391,976 バイト）。
  実機は 8 音上行・3 音和音・ノイズ 3 発・PCM の左/右/中央が OK、40 秒で再起動・`[wdt]` なし。
  `gain_now()` の表外読みは e05b976 でクランプした。

## 2026-11-28 ビルドの警告 0・cppcheck の警告 0（α2 の片づけ、ユーザー指示）

**ビルドの警告**: 11/27 の全体の試しで「警告 0」と書いたのは、組み直したファイルだけを数えていた（増分の組み立て）。`src/`・シェル・SG BASIC・
mbedTLS・`third_party` のオブジェクトを消して組み直すと 53 件（重なりを除く）。
- `-Wformat-truncation` 46 件: 画面・ログ・窓の文で、長いパス・名前は切ってよい作り。`src/app/strclip.h` の `snprintf_clip`（中身は vsnprintf、
  `format(printf)` で型の検査は効く）に置き換えた。動きは変わらない。
- ただし **シェルの `cp` / `mv` の行き先のパス**（`sh_cmds.c` の `target_path`）は、切れると別の名前のファイルを作りえた。長すぎれば
  `File name too long` で断るようにした（以前は黙って切っていた）。
- `-Wmisleading-indentation` 3 件（1 行に 2 つの `if`。動きは字下げどおりで正しかった）、`-Wenum-compare` 4 件（`_Static_assert` を int で比べる）、
  MicroPython のヘッダの `-Wunused-parameter` 2 件（`pyrun.c` で取り込む間だけ黙らせる。third_party は直さない）。
- 結果: 全部組み直して警告 0。

**cppcheck（2.18、`scripts/make_docs.sh` と同じ指定）**: 警告 36 件（ほかに「分岐が多いので解析を打ち切った」知らせ 204 件）。
- 本物の手直し: `fsplit.c` の使っていない欄 2 つ・`c0task.c` / `cpubench.c` の 0 を OR する所・`music_meta.c` の残った代入・`sgn_codec.c` の
  決して真にならない確かめ・`cpubench.c` の使わない長さ・`songlen.c` の const・`sidplay_main.c` の `5u * rate`（64 ビットで計算する）・
  `cpu6502.c` の関数と同じ名前の変数。
- 誤検出は、その行（複数の場所にまたがる指摘は**最後の場所**の行）の直前に `// cppcheck-suppress 種類 ; 理由`。弱いシンボルの `rb_vm_slot`・
  守りの NULL の確かめ（BASIC の `ast_get`）・符号なしの時計の差・計時の `api->us() - t0`（c0test）・r の中を指すポインタ（cpubench）など。
- `make_docs.sh` の除外: `banner_objs.inc` は相対のパスで出るので頭の `/` を外した。`sndmgr.c` の `internalAstError` は cppcheck の構文木の作り損ね。
- 結果: 警告 0（知らせ 204 だけ）。基準 `docs/baseline/cppcheck.sarif` を置き換えた（前は知らせ 87 だけ）。

**ほかに片づけたもの**
- `apps/stress/stress.c`: 結果の行（約 240 字）を出す `logf_` の受け場が 200 字で、`errors` / `verify_ng` が切れていた -> 320 字。実機で行の最後まで出る。
- `scripts/test_device.py`: 始めに試し用のドライブの準備（中身を読める）まで 60 秒待つ。`shift_f_keys` はカーソルが `MANDEL.RB` に来たのを画面で確かめてから送る。

**確かめ**: ホスト `test_music_meta`・`test_music_seek`・`test_sgnano_audio`・`test_fsplit`・`test_sidplay`・`test_archive` OK。実機 `stress_sgx.sh` PASS
（`errors 0 verify_ng 0` まで読める）・`test_device.py` 20/20。sidplay.sgx を S:/bin に入れ直した（cpubench.sgx は S: に無いので入れ直していない）。

## 2026-11-30 ファームウェアのコーディングルール（α3、文書の制定）

**ユーザー指示**: ファームウェアのコーディングルールをルートの `firmware_codingrule.md` に定める。α3 リリースまでに文書を完成させる。
ベースは Linux カーネルのコーディングルール（`Documentation/process/coding-style.rst`）で、これに「式の 1 演算ごとに括弧を必ず付ける」を加える。
**ただし、コーディングルールの文書にはベース（Linux / カーネル）の名前を残さない**（ユーザー指示）。ベースの記録はこの節にだけ残す。
文章は翻訳・転載ではなく、sgnano 向けに書き下ろした（元の文章をそのまま取り込まないため）。ユーザーの目的は、
「すべての演算子の優先順位を人間が暗記しなくても、括弧で式のまとまりを目で追えるようにする」こと。

**文書を書く前に決めたこと**（ユーザーの回答）:

| 項目 | 決めたこと |
|---|---|
| 対象 | `src/`・`apps/`・`sdk/sgx/` の C とヘッダ。`third_party/`・生成物・アセンブリ・`Makefile`・Python は対象外 |
| インデント | 4 スペース（現在のコードに合わせる）。タブは使わない |
| 行の長さ | 80 桁を目標。超える場合は演算子の後ろで折り返す |
| 関数の開き括弧 | 同じ行（現在のコードに合わせる） |
| typedef | `_t` の typedef を認める（`typedef struct { ... } foo_t;`） |
| 1 行の if | `if (x) return;` は禁止。1 文でも改行し、1 行に複数文を書かない。中括弧は 1 文なら省略可。ただし if / else の片方に必要なら両方に付ける |
| コメント | `//` を基本に `/* */` を併用。日本語で「なぜ」を書く |
| 守らせ方 | 文書＋レビュー。自動チェックは α3 では作らない |
| 適用 | 文書は α3 で制定。**コードへの適用は、別に行う一括適用から**。それまでは既存コードも新規コードも、この規約に合わせて書き換えない |

**括弧の規則**（ユーザーの回答をもとに決めた）:

- 二項・三項・代入・単項（`-` `!` `~` `*` `&` `++` `--`）の演算結果を括弧で囲む。キャストと `sizeof` は囲まない。
- 一番外側が演算の式を、代入の右辺・`return`・`case`・初期化子に置くときは、式全体をさらに 1 組囲む。
- `if` / `while` / `switch` の条件、`for` の header、関数呼び出しの引数、配列の添字、`sizeof` のオペランドは、構文の括弧・区切りを式全体の括弧として使う（二重にしない）。
- 演算を含まない式は括弧を増やさない（`x = y;`、`if (flag)`、`f(x)`、`a[i]`）。
- 単項演算子だけの式は、単項の括弧が式全体の括弧を兼ねる（`x = (-a);`）。
- 符号付きの定数（`-1`、`-EINVAL`）はリテラルとして扱い、括弧を付けない。
- `#if` とマクロは対象外（従来のマクロの括弧）。
- 1 演算ごとの括弧の理由は、優先順位の暗記を不要にすること。たとえば `a + b * c` は `(a + (b * c))`、`a & 1 == 0` は `((a & 1) == 0)` と書く。

**作った・直したもの**:

- `firmware_codingrule.md`（新規）: 目的・適用範囲・インデント・行・空白・制御文・括弧・命名・型・関数・コメント・マクロ・エラー処理・並行処理・メモリ・浮動小数点・文字列・試験・レビューのチェックリスト・括弧の早見表。
- `docs/README.md`: 一覧に `firmware_codingrule.md` を追加。
- `CLAUDE.md`: 冒頭の文書の案内にコーディングルールを追加。「決まりごと」に、適用は一括適用からで、それまでは書き換えないことを追加。
- `AGENTS.md`: §5 の「必ず守る決まり」の表に、コーディングルールと適用時期を追加。
- `TODO.txt`: α3 の項目を追加。文書の制定は済み、一括適用は未実施と書いた。

**確かめたこと**:

- `firmware_codingrule.md` に `Linux`・`linux`・`カーネル`・`kernel` の語が残っていないことを `grep` で確認した（0 件）。ベースの記録はこの節だけ。
- コードは変更していない。したがってビルド・ホスト試験・実機試験はしていない（**未実施**）。文書のコード例もコンパイルしていない（**未確認**）。
- 文書の例は、この節で決めた括弧の規則に合わせて手で見直した。`if` / `for` / `while` / `return` / `case` / `sizeof` / キャスト / マクロの例を一通り確認した。

**残り**:

- 既存コードへの一括適用（α3 の間の別の機会、別の項目）。適用開始の日を決め、そのときに `src/`・`apps/`・`sdk/sgx/` をまとめて直す。新規コードへの適用もその時から。
- 自動チェック（括弧・行幅・空白）は作っていない。必要になったら `scripts/check_style.py` のような形で足す。
- 文書のコード例を C11 としてコンパイルする確かめはしていない。規約を運用し始める前に、代表的な例を試験にしておくとよい。

**コミット**: `42494ee`（文書の制定）。

## 2026-11-30 コーディングルールの自動チェック（`scripts/check_style.py`）

**ユーザー指示**: コーディングルールの自動チェックを作る。文書 `firmware_codingrule.md` のうち、機械的に見つけられる違反を検査する。

**作ったもの**:

- `scripts/check_style.py`: 検査器。ファイルかディレクトリを引数に取る。`--all` で `src/`・`apps/`・`sdk/sgx/` をまとめて検査する。
- `scripts/test_check_style.py`: 検査器自身の試験（37 項目）。`scripts/test_all.sh` に `test_check_style` として入れた。

**見るもの**:

- タブ、行末の空白、80 桁を超える行（`style:allow-long-line` で例外。前の行に書いてもよい）
- 1 行に 1 文（`if (x) return;`、`a = 1; b = 2;`、`for` の `;` は除く）
- 関数・制御文の開き括弧が同じ行か、`} else {`・`} while` が同じ行か
- §5 の括弧:
  - 二項・三項・代入・単項の演算結果
  - 代入の右辺・`return`・`case`・初期化子の式全体
  - `if` / `while` / `switch` / `for` / 引数 / 添字 / `sizeof` の構文の括弧
  - 演算のない式、単項だけの式の二重の括弧
  - キャストと `sizeof` の例外、`#if` とマクロの本体は対象外

**見ないもの**（レビューで見る）:

- 命名、typedef の使い方、コメントの質、エラー処理の正しさ、並行処理の設計
- アセンブリ、C++、`third_party/`、生成物
- インデントの桁そのもの（タブは見るが、継続行のそろえ方は見ない）
- マクロの本体と `#if` の条件（規約で対象外）

**設計の決めたこと**:

- **既定では全木を走査しない**。既存コードはまだ規約に合っていないので、引数でファイルを指定する。一括適用のときに `--all` を使う。
- C の式を独自のトークナイザと Pratt パーサで読む。`pycparser` などは使わない（括弧の有無を AST から復元できないため）。
- 宣言・関数ポインタ・配列の宣言を式と間違えないように、文の先頭を見て宣言を飛ばす。複雑な宣言・GNU 拡張・マクロ展開は扱わない。解析できなかった式は黙って飛ばし、`--verbose` で表示する。
- 負の定数（`-1`、`-ENOMEM`）はリテラルとして扱い、括弧を要求しない。`-a` のような単項は括弧を要求する。
- `sizeof(*p)` は `sizeof` の括弧を単項の括弧として使える（§5.7）。`sizeof((*p))` は二重として指摘する。
- 80 桁は全角を 2 桁として数える。

**確かめ**:

- `python3 scripts/test_check_style.py`: 37/37 OK。
- `bash -n scripts/test_all.sh`: 構文 OK。
- `python3 scripts/check_style.py --all --quiet`: 600 ファイル、148,666 件（2026-11-30 の現状。規約を適用していないので、これは「違反の件数」であって検査器の不具合ではない）。2 分 7 秒。
- 実ファイル（`src/app/banner_job.c`・`src/ruby/rbfh.c`・`src/input/usbfat.c`・`src/video/text.c`・`src/sgx/sgx.c` など）で、落ちずに最後まで走ることを確認した。宣言を式と間違える誤検出（関数ポインタの typedef、`void *p` の引数、配列の宣言）を 2 回直した。
- **コードは変更していない**。ビルド・実機試験はしていない（未実施）。`test_all.sh` の全体は回していない（新しい試験だけを実行した）。

**残り**:

- 一括適用のときに `--all` を通し、出た指摘を直す。自動修正は作っていない。
- インデントの桁（4 スペース）と、`if` / `else` の片方だけ中括弧、`switch` の `default` などは、まだ自動で見ていない。必要なら足す。
- 複雑な宣言・GNU 拡張で解析できなかった式は、レビューで補う。

**コミット**: `93f1f0a`（検査器）。

## 2026-12-01 コーディングルールの一括適用（括弧とレイアウト）

- **ユーザー指示**: α3 のコード全体（`src/`・`apps/`・`sdk/sgx/`。`src/basic`・`src/sgnano-audio`・
  `src/sgnanoime` も sgnano 本体が正本なので含める）に適用する。**長いコメントは自動で折らず、
  手で直す**（2026-12-01）。
- **括弧（§5）**: `scripts/style_fix.py` を試作した。`check_style.py` の構文木に式の範囲
  （`start_i` / `end_i`）を持たせ、`paren.op` / `paren.whole` の位置に括弧を挿す。式の意味は
  変えない。1 回で式全体の二重の括弧が揃わないことがあるので、指摘が減らなくなるまで繰り返す。
  `src/app` → `src/basic` → `src` 全体 → `apps`・`sdk/sgx` の順に適用し、各段でビルドした。
  - 誤検出の修正: `for (Node *a = ...)` や `for (void (**f)(void) = ...)` のような **for の宣言**を
    式と見ない（型で始まる節は宣言とし、右辺だけを式として見る）。
  - 実績: `src/` 261 ファイル・`apps/`+`sdk/sgx/` 90 ファイル。括弧の指摘は 0。
- **レイアウト（§3）**: clang-format 23.1.5（pip の `clang-format`）を次の設定で使った:
  `IndentWidth: 4`・`ColumnLimit: 80`・`BreakBeforeBraces: Attach`・
  `AllowShortFunctionsOnASingleLine: None`・`AllowShortIfStatementsOnASingleLine: Never`・
  `AllowShortBlocksOnASingleLine: Never`・`SpaceBeforeParens: ControlStatements`・
  `PointerAlignment: Right`・`SortIncludes: false`・`BreakStringLiterals: false`・
  **`ReflowComments: false`**（日本語コメントを折らない）。
  - 600 ファイル。指摘は **148,099 → 7,756**。内訳は長い行（コメント 5,898・コード 1,194・
    文字列 627 など）、`else` 34、`one_line` など。括弧・タブ・行末・中括弧・do-while は 0。
  - ビルド OK。実機の `test_device` は **20 / 20**（整形後のビルド）。`mkdir_newfile` は
    フォルダを開いた画面が出るまで待つように直した（1.5 秒だけで `n` を送ると busy になった）。
- **cppcheck（2026-12-01）**: 2.18 で、外部チェックアウトの `tinyusb-master` の `#error` を
  パス除外し（`scripts/make_docs.sh`）、誤検出の `cppcheck-suppress` を警告行の直前に置き直した。
  エラー 0・警告 0（分岐打ち切りの note 208）。`docs/baseline/cppcheck.sarif` を更新。
- **残り**: 長いコメント/文字列は **80 桁を目標として残す**（2026-12-01 ユーザー判断。
  自動で折らない）。`src/tusb_config.h` は手で直して 0 にした。全体では 7,693 行
  （499 ファイル。`filer.c` 336・`sgx_api.h` 283・`rbrun.c` 212 など）。
  括弧・`else`・1 行 1 文・中括弧は 0。
- **コミット**: `6669520`（src の括弧）・`aa512d9`（apps/sdk）・`ec39d8e`（レイアウト）・
  `9673509`・`0fd4462`（検査器）・`25516ce`（修正器）・`711ddfb`（テストの待ち）。

## 2026-12-05 コード監査 2 回の対処の記録（申し送り HANDOFF_audit / HANDOFF_audit2 の要約。どちらも役目を終えて消した）

別のエージェントの読み取り専用の監査 2 回（2026-12-04）の指摘を直した。指摘の本文（箇所・原因・直し方）は各コミットの
説明に書いた。ここは項目とコミットの対応だけ。

**第 1 回**（描画・USB・Fumit・GFX・IME。高 11・中 16・低・文書の食い違い）
| 項目 | コミット |
|---|---|
| H5・H6・M1〜M5（描画・ローレゾ・バナー） | `b2b8d731` |
| H1〜H4・M13・M14・M16（USB） | `a600904b` |
| H7〜H11・M6〜M12（Fumit・GFX・IME。Fumit に ESC が届かず保存されなかった件も） | `8092dc5c` |
| M15・低い項目 | `7918ee62`・`c4eb9019` |
| §4 文書の食い違い | `dcbdf621`・`a23b3753`・`10dc14ea` |

**第 2 回**（シェル・RTOS・3 言語の同時実行・GFX・動的ロード・I2C・CD。高 17・中 24・低 16）
| 項目 | コミット |
|---|---|
| H2-1〜H2-6（シェル・SGX の後片づけ） | `b9aadd1f` |
| H2-7〜H2-9（RTOS のシグナル・ミューテックスの MB_ERR_INTR を見ない 15 か所） | `a0e4ccd5` |
| H2-10〜H2-14（GFX・TrueType） | `865cf574` |
| H2-15〜H2-17（動的ロード・バックパック I2C・CD） | `2e3433fa`（実機の確かめ `cf02f034`） |
| M2-1〜M2-10（シェル） | `2ed918ee` |
| M2-11・M2-12・M2-14（Ruby・Python の同時実行） | `7717a7af` |
| M2-13（FB の取り直しの排他・子が借りた FB） | `5d99c81f` |
| M2-15（止められた子の PIO2・画像） | `8ee7f849` |
| M2-16〜M2-20（GFX） | `27bd5b64` |
| M2-21・M2-22（動的ロード・音のモジュール） | `a97214e0` |
| M2-23（組み立ての道具の再配置の検査） | `b7ad2e7b` |
| M2-24（基板の見分け・I2C の引数・CD・フォントの索引） | `ca13a195` |
| 低 16 件 | `18b0fa0e` |

試しの途中で見つけて直したもの（ユーザー報告・指示）: 背景ジョブの名前と `system` のあとの出力のずれ（`2ed918ee`）、
Ctrl-Z の直後の 1 行目が消える件（`a87f696e`）、シェルの前景の `python -c` で `input()` に字が届かない件（`1fc2715c`）。
経緯は `docs/notes/system.md` の 2026-12-05 の節。試しの直し: `test_sgmod_hw.py` の待ち方（`9851ef6c`、`docs/notes/audio.md`）。
残りは `TODO.txt` の「`test_sgmod_hw` の Test 7」。

## 2026-12-06 CPU エミュレータ共通部品: 8086 / 80186 / NEC V30 / 80286（`apps/lib/cpu/cpu8086.{h,c}`）

- **ユーザー指示（α4）**: `apps/lib/cpu/`（`SPEC_sidplay.md` §5.2.1 の共通 CPU 部品）に 8086・80186・NEC V30・80286 を追加。
- **作り**: 1 つの共通コア（`cpu8086.{h,c}`）で `cpu8086_model_t`（`8086` / `80186` / `V30` / `80286`）を切り替える。外部依存は `<stdint.h>`・`<stdbool.h>` のみ。
  - 先頭 1MB は 4KB ページ × 256 の表（`rd_page` / `wr_page`）で高速化し、80286 の 1MB 超（最大 16MB・24 ビット、`cpu80286_set_a20` で A20 制御可）はコールバックへ流す。
  - **8086**: 全基本命令・エイリアス（`0x0F POP CS`・`0x60..0x6F Jcc`・`0xC0/C1/C8/C9`・`0xD6 SALC`）・シフトカウント非マスク・`PUSH SP` デクリメント後・`DIV 0` 次命令復帰。
  - **80186**: `PUSHA`/`POPA`/`BOUND`/`PUSH imm`/`IMUL imm`/`INS`/`OUTS`/即値シフト `0xC0/C1`/シフトカウント `& 0x1F`/`ENTER`/`LEAVE`/未定義命令 INT 6（#UD）/`DIV 0` 当該命令復帰。
  - **NEC V30**: 80186 拡張に加え `TEST1`/`CLR1`/`SET1`/`NOT1`・`ADD4S`/`SUB4S`/`CMP4S`/`ROL4`/`ROR4`・`INS`/`EXT`・`REPNC`(`0x64`)/`REPC`(`0x65`)・`BRKEM`/`RETEM`/`CALLN` による **8080 エミュレーションモード**（MD=0、8080 命令セット）。
  - **80286**: リセット `F000:FFF0`（ベース `0xFF0000`）・`PUSH SP` デクリメント前・`FLAGS`（IOPL/NT）・`ARPL`・`0F 00`（`SLDT`/`STR`/`LLDT`/`LTR`/`VERR`/`VERW`）・`0F 01`（`SGDT`/`SIDT`/`LGDT`/`LIDT`/`SMSW`/`LMSW`、PE は 1→0 不可）・`LAR`/`LSL`/`LOADALL`（`0F 05`）・`CLTS`（`0F 06`）・プロテクトモードの GDT/LDT デスクリプタキャッシュ・IDT 割り込み/トラップゲート・エラーコード付き例外。
- **検証**:
  - コーディングルール検査: `python3 scripts/check_style.py apps/lib/cpu/cpu8086.h apps/lib/cpu/cpu8086.c` → **2 ファイル、0 件**（`gcc -O2 -Wall -Wextra -Werror` 警告 0）。
  - ホストユニットテスト（`scripts/test_cpu8086_unit.py`、`scripts/test_all.sh` に登録）: **108 pass, 0 fail**（4KB ページ表あり・コールバックのみの両方で全 4 モデル＋V30 8080 モード＋80286 プロテクトモード・24bit・LOADALL・A20 を検証）。
  - SingleStepTests（8086、MIT）ランナー（`scripts/test_cpu8086.py` + `scripts/host_cpu/ss8086.c`）: 代表 61 命令 × 100 ケースで **50 / 61 命令が 100/100 完全一致**（`AAD` の CF を実機仕様に修正して 100/100 化）。残る 11 命令の差異は `DAA`/`DAS`/`AAS` の未定義 OF と `MUL`/`IMUL`/`DIV`/`IDIV` の未定義フラグ（SF/ZF/PF/AF）のみ。
- **未確認**: 実機 SGX アプリからの組み込み・動作、80286 のプロテクトモード特権遷移（リング 3↔0 の TSS 切替・コールゲート・タスクゲート）。

### Intel 80386（`apps/lib/cpu/cpu386.{h,c}`、2026-12-06）

- **ユーザー指示（α4）**: `apps/lib/cpu/` に Intel 80386（IA-32）を追加。16 ビット専用コア `cpu8086.{h,c}` とは分離し、`cpu386.{h,c}` として独立実装（`SPEC_sidplay.md` §5.2.1 統一 API）。
- **機能**: 32 ビット汎用レジスタ `EAX..EDI`・`EIP`・`EFLAGS`（VM/RF）・6 セグメント（`ES/CS/SS/DS/FS/GS`）・`CR0/CR2/CR3`・`DR0..DR7`・`0x66`/`0x67` オーバーライド・32 ビット ModR/M + SIB・32 ビットプロテクトモード（32 ビット GDT/LDT/IDT 割り込み＆トラップゲート）・**2 段ページング（`CR0.PG`・PTE A/D ビット更新・`#PF(14)` ＆ `CR2`）**・386 拡張命令（`Jcc rel32`・`SETcc`・`BT/BTS/BTR/BTC`・`SHLD/SHRD`・`IMUL r,r/m`・`LSS/LFS/LGS`・`MOVZX/MOVSX`・`BSF/BSR`・`MOV CR/DR`・`PUSHAD/POPAD`・`PUSHFD/POPFD`・`CWDE/CDQ`・32 ビットストリング・`A20` 制御）。
- **検証**:
  - `python3 scripts/check_style.py apps/lib/cpu/cpu386.h apps/lib/cpu/cpu386.c` → **2 ファイル、0 件**（`gcc -O2 -Wall -Wextra -Werror` 警告 0）。
  - `python3 scripts/test_cpu386_unit.py`（`scripts/test_all.sh` に追加）→ **30 pass, 0 fail**（4KB ページ表あり・コールバックのみの両方でリセット・0x66/0x67 SIB・32bit PM・386 拡張命令・32bit IDT・2 段ページング＋`#PF(14)`＋`CR2`・A20 を検証）。
- **未確認**: 実機 SGX アプリからの組み込み動作、リング 3↔0 の TSS スタック切替・仮想 8086 モードの実プログラム実行。

## 2026-12-06 IBM PC/AT（386SX）エミュレータ＋自前最小 BIOS＋VGA（`apps/pcemu/`）

- **ユーザー指示（α4）**: Microsoft 公開の MIT ライセンス MS-DOS 4.0 を動かすことを目標に、**386SX 仮定**・**自前最小 HLE BIOS**（SeaBIOS / Bochs BIOS / GLABIOS は GPL/LGPL のため本体リポジトリに入れられない）・**VGA エミュレーション**の PC/AT エミュレータ `apps/pcemu/`（`pcemu.sgx`）を段階実装。
- **段 1（実装済み）**:
  - `apps/pcemu/pc.{h,c}`: `apps/lib/cpu/cpu386.{h,c}` を 386SX（24 ビット・16MB `addr_mask`）として組み込み。先頭 640KB は 4KB ページ表で直結。A20（ポート `0x92`）、8259A PIC、8253 PIT（18.2Hz）、8042 キーボード、CMOS/RTC、BIOS トラップ（I/O ポート `0xF0`）。
  - `apps/pcemu/bios.c`: `F000:0000..FFFF` に自前最小 BIOS ROM スタブ（各割り込みベクタ `OUT 0xF0, AL; IRET`、リセット `F000:FFF0 -> F000:E05B -> INT 19h`）を生成し、C 側の HLE ハンドラで BDA 初期化および `INT 08h/09h/10h/11h/12h/13h/14h/15h/16h/17h/19h/1Ah` を実装。
  - `apps/pcemu/vga.{h,c}`: VGA テキスト（Mode `00h..03h`・`07h`）、Mode `13h`（320×200×256 リニア）、Mode `12h`（640×480×16 4 プレーン、Write Mode 0..3 / Read Mode 0..1 / Map Mask / Bit Mask / ラッチ）、DAC / Sequencer / GC / CRTC / AC レジスタ。
  - `apps/pcemu/pcemu.c` + `apps/CMakeLists.txt`: SGX フロントエンド（`pcemu.sgx`、`FLAGS 1`、`STACK 32768`）。テキストは画面モード 1、Mode 13h は画面モード 7（`SGX_MODE_BM_CACHED` + `bm_flush`）、Mode 12h は画面モード 3（640×480 CLUT8）、F12 で終了。
- **検証**:
  - コーディングルール検査: `python3 scripts/check_style.py apps/pcemu/*.h apps/pcemu/*.c` → **6 ファイル、0 件**。
  - ホストユニットテスト（`scripts/test_pcemu.py` + `scripts/host_cpu/test_pcemu.c`、`scripts/test_all.sh` に追加）: **9 pass, 0 fail**（ブートセクタ起動 → INT 13h 読み込み → INT 10h テレタイプ出力 → INT 12h/15h/1Ah → INT 16h ブロッキングキー入力＆エコー → VGA Mode 13h + DAC → VGA Mode 12h 4 プレーン）。
  - ARM Cortex-M33 向けビルド: `PICO_TINYUSB_PATH=~/tinyusb-master ninja -C build pcemu` → **`build/sgx/pcemu.sgx` 生成成功**（`image 43600 bytes, 345 relocations`, text 43,480 / data 116 / bss 70,104）。
- **未確認（段 2 以降）**: 実際の MS-DOS 4.0（MIT）起動ディスクイメージでのホスト・実機起動試験、VGA Mode 13h/12h および CGA モード（04h/06h）の実機描画確認、キーボードスキャンコード網羅、ハードディスク書き込み・XMS/HIMEM・マウス INT 33h・PC スピーカー。

### `apps/pcemu/` 段 2: MS-DOS 4.0（MIT）および FreeDOS 1.4 最新版の起動検証（2026-12-06）

- **ユーザー指示（α4）**: MS-DOS 4.0（MIT 公式 `microsoft/MS-DOS` の `v4.0-ozzie/bin/DRDOS1_IMD.img`、360KB）および FreeDOS 1.4 最新版（`FD14-FloppyEdition.zip` 内 `144m/x86BOOT.img`、1.44MB）をホスト診断ランナー（`scripts/host_cpu/run_pcemu.c`）で起動検証。
- **発見・修正した不具合と不足機能**:
  1. **`cpu386.c` の `0xE9`（`JMP rel16/rel32`）評価順序バグ**: `c->eip + fetch16(c)` で左辺 `c->eip` が `fetch16(c)` の副作用より先に評価され、常に 2 バイト（32bit なら 4 バイト）手前へ飛んでいた → `d = fetch16(c)` を先に評価するよう修正。
  2. **BIOS `INT 08h` → `INT 1Ch` 呼び出し & `INT 1Eh` Diskette Parameter Table**: `F000:E080` に `OUT 0xF0, AL; INT 1Ch; IRET`、`F000:EFC7` に 11 バイト DPT を配置し `IVT[0x08]` / `IVT[0x1E]` および `INT 13h AH=08h` の `ES:DI` へ設定。
  3. **BDA キーボードバッファ同期 & `HLT` 中のタイマー進行**: `pc_push_key()` と `INT 16h` を BDA（`0040:001A..003D`）ベースへ統一し、`pc_run()` が `HLT` 中も PIT タイマーを進めて IRQ 0 で復帰するよう修正。
  4. **8237 DMA（Ch2）＋ uPD765 FDC（`0x3F2/0x3F4/0x3F5/0x3F7` + IRQ 6）＋ 動的 PIT 周期**: Multitasking MS-DOS 4.0（1984 年版）は `IBMBIO.COM` 内で FDC を直接駆動し PIT を高速周期へ再プログラムするため、`pc.c` に DMA Ch2 + FDC（SPECIFY / RECALIBRATE / SEEK / SENSE INT / SENSE DRIVE / READ / WRITE）および `pit_reload[0]` 連動の動的 PIT 周期を追加。
  5. **`pcemu.c` のスキャンコード拡充**: `ascii_to_scancode()` を英数字・記号の XT/AT スキャンコードに対応（独自 `INT 09h` を持つ MS-DOS 4.0 でも入力可能に）。
- **検証結果（ホスト）**:
  - **MS-DOS 4.0（MIT、`DRDOS1_IMD.img`）**: `IBMBIO.COM` → `IBMDOS.COM` → `CONFIG.SYS` → `COMMAND.COM` → `AUTOEXEC.BAT`（`date`/`time`）→ `A:\>` プロンプト到達。`ver`（`MS-DOS Version 4.00`）および `dir`（10 File(s), 106496 bytes free）の完全実行を確認。
  - **FreeDOS 1.4 最新版（`144m/x86BOOT.img`）**: 言語選択メニュー → `FreeCom version 0.86` → インストーラ `[Y,N]?` で `N` → `A:\>` プロンプト到達。`ver` および `dir`（`FREEDOS`, `FDAUTO.BAT`, `FDCONFIG.SYS`, `KERNEL.SYS`, `SETUP.BAT`）の完全実行を確認。
  - `check_style.py`: 対象 8 ファイル（`cpu386.{h,c}`, `pcemu/*.{h,c}`）→ **0 件**。
  - `test_cpu386_unit.py`: **30 pass, 0 fail**、`test_pcemu.py`: **9 pass, 0 fail**。
  - `ninja -C build pcemu`: **`build/sgx/pcemu.sgx` 生成成功**（45,744 B、366 relocations）。
- **未確認**: 実機（RP2350B）上での `pcemu.sgx` による MS-DOS 4.0 / FreeDOS 1.4 起動および VGA グラフィックモード描画確認。
- **【追記 2026-12-06 実機検証】**: 実機（RP2350B）で `pcemu.sgx`（45,768 B）による MS-DOS 4.0（`msdos40_disk1.img`）および FreeDOS 1.4 + VGA Mode 13h 256B デモシーン 2 本（MIT: `ern0/256byte-xorlissj` の `XORLISSJ.COM`、`ern0/256byte-mzesolvr` の `MZESOLVR.COM`）を実行。実機試験で見つけた不具合を修正: `pcemu.c` で UART キーの `SGX_KEY_UART`（`0x10000`）をマスクせず全 UART キーが無視されていた件と、`sgx->stop_requested()` 未チェックを修正し、`F12` で正常終了（`RSTAT 0 実行 132.380 秒`）まで確認。表示統計は `underrun=0, fifo_stall 増加 0, recover=0, late_lines=0, min_ready=24..25`。テスト用 `A:/!pcemu_test` は終了後に削除済み。未確認: 実機モニタ上の VGA Mode 13h デモ描画の目視品質（`SHOT` は PSRAM 連続 614KB 不足で未保存）。

## 2026-12-06 NEC PC-9801SX 互換エミュレータ（386SX / EGC / YM2608B・YM2203、`apps/pc98emu/`）

- **ユーザー指示（α4）**: 386SX・EGC（16色）・YM2203 / YM2608B 音源・FreeDOS(98) をターゲットとした PC-98 エミュレータ `apps/pc98emu/`（`pc98emu.sgx`）を新規実装（実機 BIOS ROM・GPL/LGPL なしの自前最小 HLE BIOS）。
- **構成**:
  - `apps/pc98emu/pc98.{h,c}`: `apps/lib/cpu/cpu386.{h,c}` を 386SX（24 ビット 16MB 空間、A20 ポート `0xF2/0xF6`）として組み込み。先頭 640KB は 4KB ページ表直結。デュアル 8259A PIC（`0x00/0x02`, `0x08/0x0A`、スレーブ IRQ 7）、8253 PIT（`0x71..0x77`、動的周期）、8255 PPI（`0x31..0x37`）、8251 キーボード（`0x41/0x43`）、PC-98 キーボードリングバッファ（`0000:0502..0528`）同期。
  - `apps/pc98emu/egc.c`: テキスト VRAM（`A0000..A3FFF`、文字 8KB + 属性 8KB）、グラフィック 4 プレーン（`A8000/B0000/B8000/E0000`、640×400×16 色）、アナログパレット（`0xA8..0xAE`）、GRCG（`0x7C/0x7E`、TCR/TDW/RMW）、**EGC（`0x04A0..0x04AE`、FGC/BGC・パターン・ROP・マスク・4 プレーン同時読み書き）**、GDC ステータス（`0x60/0xA0` VSYNC）。
  - `apps/pc98emu/opna.c`: **YM2608B（PC-9801-86、`-86` 既定、`0x188..0x18E`, `0xA460=0x40`）/ YM2203（PC-9801-26K、`-26k`）** レジスタ・タイマー A/B・IRQ 12（`INT 14h`）・SSG 3ch + FM 6ch/3ch 軽量リアルタイム音声合成（44.1kHz ステレオ PCM）。
  - `apps/pc98emu/bios98.c`: `E8000..FFFFF`（96KB）に自前最小 BIOS ROM（`F800:1000+vec*4` トラップ、リセット `FFFF:0000 -> F800:605B -> IPL`）を配置し、BIOS ワークエリア（`0000:0400..05FF`）、IPL 起動（2HD 1024B/sec `1FC0:0000` / 1.44MB `1FE0:0000`）、`INT 18h`（CRT/キー）、`INT 1Bh`（FD/HD 1024B・512B 読み書き/センス）、`INT 1Ch`（RTC BCD 6 バイト）を実装。
  - `apps/pc98emu/pc98emu.c` + `apps/CMakeLists.txt`: SGX フロントエンド（`pc98emu.sgx`、`src/storage/vimg_fmt.c` をリンクし `.img`/`.hdm`/`.fdi`/`.d88`/`.nfd` 直接起動対応、テキスト面は sgnano PC-98 互換属性へ直描画、グラフィック ON 時は画面モード 3 で 640×400×16 色合成、`stream_open(0, 44100)` で YM2608B/YM2203 音声出力、`F12` / `RSTOP` で終了）。
- **検証**:
  - `python3 scripts/check_style.py apps/pc98emu/*.h apps/pc98emu/*.c` → **6 ファイル、0 件**。
  - `python3 scripts/test_pc98emu.py`（`scripts/test_all.sh` に追加）→ **9 pass, 0 fail**（IPL 起動 → テキスト VRAM → `INT 1Bh` 1024B 読み込み → `INT 1Ch` RTC → `INT 18h` キー待ち＆エコー → EGC 4 プレーン FGC ROP → YM2608B ID & SSG 合成）。
  - ホスト診断ランナー（`scripts/host_cpu/run_pc98.c`）で **FreeDOS(98) 2HD 1.25MB（`lpproj/fdkernel` `fd98_2hd.img`、1024B/sec）** を起動: `FDXMS286`（XMS/HMA 認識）→ `FreeCom 0.85a_DBCS (PC98)` → `A:\>` プロンプト＋最下行ファンクションキー表示 → `ver`・`dir`（23 ファイル＋日本語 JIS 漢字セル出力）まで完全動作確認。
  - `ninja -C build pc98emu` → **`build/sgx/pc98emu.sgx` 生成成功**（49,696 B、412 relocations）。
- **未確認**: 実機（RP2350B）上での `pc98emu.sgx` による FreeDOS(98) 起動・EGC 16 色描画・YM2608B/YM2203 音声出力、および JIS 漢字 VRAM セルの Unicode 変換表示（現在は左半分を `□` で簡易表示）。
- **【追記 2026-12-06 JIS 漢字描画・実機検証・A: 配備】**:
  - `apps/pc98emu/jis_tbl.c`（94×94 = 8,836 エントリの JIS X 0208 → Unicode BMP 変換表、`pc98_jis_to_ucs2()`）を追加し、`apps/pc98emu/pc98emu.c` の全角漢字セル描画を `sgx->text_put()` による実漢字表示へ対応（`check_style.py` 対象 2 ファイル 0 件）。
  - 実機初試行で `ram_sz = 1.5MB`（1,638,400 B）が PSRAM の連続空き最大（1,376,256 B）を超えて OOM になったため、`ram_sz` を `1MB`（640KB 基本メモリ + 上位空間）へ変更し、さらに `VIMG_FMT_RAW_FDD` 読み込み時は `raw` バッファをそのまま利用して二重確保を排除した。
  - 再ビルド: `build/sgx/pc98emu.sgx`（image 67,448 B / ファイル 69,092 B、411 relocations）。ホストテスト `scripts/test_pc98emu.py`: **9 pass, 0 fail**。
  - ユーザー指示により実機 `A:` ドライブ（exFAT 320GB）へ恒久配備:
    - `A:/pcemu/`: `pcemu.sgx` (47,232 B), `msdos40_disk1.img` (368,640 B), `freedos14_boot.img` (1,474,560 B), `freedos14_demo.img` (1,474,560 B)
    - `A:/pc98emu/`: `pc98emu.sgx` (69,092 B), `fd98_2hd.img` (1,261,568 B), `fd98_144.img` (1,474,560 B)
  - 実機（RP2350B、`alpha4`）検証: `RBRUN A:/pc98emu/pc98emu.sgx	A:/pc98emu/fd98_2hd.img` で FreeDOS(98) 2HD を起動し、YM2608B 44.1kHz ストリーム開始、`ver` / `dir` キー入力、`F12` による `code 0` 正常終了（`RSTAT 0 実行 30.443 秒`）およびファイラー復帰を確認。表示統計は `underrun=0, fifo_stall +0 (60->60), recover=0, late_lines=0, min_ready=24`（音声ストリームは 30.4 秒間に `underruns 339`、1 フレームあたりの CPU 命令予算調整は今後の課題）。
  - **未確認**: 実機モニタでの JIS 漢字表示・EGC 16 色描画の目視確認、およびスピーカーでの YM2608B/YM2203 実音確認。
- **【追記 2026-12-06 森ベンチ（MASL）実機検証・モード 4 化・高速化】**:
  - Vector 公開の PC-98 用フリーソフト「MASL 1.40」（`masl140.lzh`）および「MASL/森ベンチ」（`mb.lzh`）を FreeDOS(98) 2HD イメージへ組み込んだ `A:/pc98emu/fd98_mori.img`（1,261,568 B）を作成・配備し、実機 RP2350B 上で `masl -e0 mb` を完走検証した。
  - 実装・修正:
    1. **GDC VSYNC 割り込み（ポート `0x64` → IRQ 2 `INT 0Ah`）** と **実時間 60Hz `frame_count()` 連動の PIT Ch0（8MHz 系 `2.4576 MHz` 基準、`reload=6144` = 400Hz → 4 分周 100.0Hz）** を実装。
    2. **PC-98 グラフィック 2 バンク（ポート `0xA4` 表示バンク / `0xA6` 描画バンク、256KB GVRAM）** を実装。
    3. **画面モード 4（640×480 CLUT4 16 色＋テキスト背景透過 `TATTR_BG_TRANS`）＋ FB 2 ページ限定確保（`fb_release()` → `fb_acquire(2u)`、PSRAM 空き +1.2MB）＋ 2 ページハードウェアフリップ（`set_disp_page`）** へ移行。テキスト面の反転（`0x0800u`）・下線（`0x2000u`）ビットも修正。
    4. **高速化**: `cpu386.c` のメモリ・命令フェッチ `static inline` 高速パスと `REP MOVSB/MOVSW/STOSB/STOSW` バルク化、`pc98.c` の GVRAM/ROM/TVRAM ページ直結と GRCG（`0x7C`/`0x7E`/`A8000..BFFFF`）最頻パス化、**ゼロウェイト SRAM 上で実行する 16bit リアルモード＋GRCG 純粋リーフエンジン `pc98_run_fast`（1,476 B・リロケーション 0 件・森ベンチ実行時ヒット率 97.2%）**、64B ブロック単位の dirty ビットマップ（`dirty_blk[2][16]`）、無音時の音源合成遅延オープン、`-O3` 最適化を導入。
  - **実機計測結果（RP2350B、`alpha4`、`masl -e0 mb`）**:
    - 初期モード 4 実装: `003.6 枚／秒` → **SRAM 高速エンジン（97.2% ヒット）＋ dirty ビットマップ後: `008.9 枚／秒`（約 2.5 倍速）**。
    - 実機モニタ上で顔アニメーション・数字とも崩れなく描画され、10.0 秒で正常終了することを確認。表示統計 `underrun=0, recover=0, late_lines=0, min_ready=17`。確定リザルト画面を 手元のファイル へ保存済み。
  - **検証**: `check_style.py` 対象 5 ファイル **0 件**、`test_cpu386_unit.py` **30 pass, 0 fail**、`test_pcemu.py` **9 pass, 0 fail**、`test_pc98emu.py` **9 pass, 0 fail**。`build/sgx/pc98emu.sgx`（image 86,224 B、238 relocations）。
- **【追記 2026-12-06 PC-9801-86 PCM FIFO＋`ymfm` YM2608B/YM2203 本格音源＋Core 0 オフロード】**:
  - **PC-9801-86 PCM FIFO（`apps/pc98emu/opna.c`, `pc98.h`, `pc98.c`）**: ポート `0xA466`（音量・FIFO 状態・L/R クロック）、`0xA468`（制御・サンプリング周波数 8 段 44.1k〜4.13kHz・bit4 書込 0 クリア IRQ フラグ）、`0xA46A`（IRQ 無効時は DAC 形式 8/16bit・L/R、有効時は IRQ しきい値 `(val+1)*128`B）、`0xA46C`（32KB FIFO 書き込み）および IRQ 12（`INT 14h`）発報を実装。さらに OPNA SSG Port A（`reg 0x0E`）読出しに `0xFF`（bit7..6=`11` = 既定ジャンパ INT5/IRQ12 + ジョイスティック未押下）を返すよう修正（従来 `0x00` だったため MASL 等が IRQ 3 と誤認し割り込み補充が走らなかった）。ホストトレースで `masl -e0 mb` が IRQ 12 を 34 回発報し `mb.pkn` の PCM 波形（`nonzero=64420, peak=11557`）を連続再生することを確認。
  - **`ymfm` YM2608B (OPNA) / YM2203 (OPN) 本格合成＋Core 0 オフロード（`apps/pc98emu/opna_ymfm.{h,cpp}`, `pc98emu.c`, `apps/CMakeLists.txt`）**: リポジトリ内 BSD-3-Clause `third_party/ymfm/src/` と `src/audio/music/ym2608_rhythm_rom.h`（Tetorica リズム ROM）を直接駆動（FM 6ch @ 55.47kHz・SSG 3ch・ADPCM-A リズム 6ch）。`sgx->task_create_core0()` による Core 0 非同期サブタスク（SPSC レジスタキュー 256 件＋SPSC ステレオ PCM リング 2,048 フレーム）で Core 1 の 386SX 実行負荷を増やさず合成可能。オーディオ出力は 32,000 Hz（64 ms リング、256 フレーム単位補充・無音時自動クローズ）。
  - **検証**:
    - `scripts/check_style.py` 対象 5 ファイル **0 件**。
    - `scripts/test_pc98emu.py` **12 pass, 0 fail**（86 PCM FIFO・IRQ 12 しきい値・`reg 0x0E` 試験追加）、`scripts/test_cpu386_unit.py` **30 pass, 0 fail**、ホスト `ymfm` FM＋リズム試験 `peak=12217` OK。
    - ARM ビルド: `ninja -C build pc98emu` → `build/sgx/pc98emu.sgx`（image 109,224 B、299 relocations）、実機 `A:/pc98emu/pc98emu.sgx` 配備済み。
    - 実機 RP2350B 森ベンチ（`masl -e0 mb`）: 32,000 Hz ストリーム開通・`underruns 1`（初回 1 回のみ）・表示 `underrun=0, recover=0, late_lines=0, min_ready=16`・Core 0 `sub_pct=2.1%`・F12 で `code 0` 正常終了を確認。FM 音楽ソフト（PMD/FMDSP 等）の実機鳴動確認は次段で実施予定。
- **【追記 2026-12-06 P.M.D. 4.8s＋FMDSP 0.85b 実機稼働・PC-98 互換修正】**:
  - KAJA 公式 `P.M.D. Ver.4.8s`（`PMD86.COM` / `PMP.COM` / `MC.EXE` / `SAMPLE*.M`）＋Vector `FMDSP 0.85b`（`fmds085b.lzh`）＋自作 15ch OPNA ショーケース曲 `OPNADEMO.M`（FM 6ch＋SSG 3ch＋リズム 6ch、`MC.EXE` で `pc98emu` 上にてコンパイル）＋`DEMO.BAT` を FreeDOS(98) 2HD イメージ `build_tools/pc98/fd98_pmd.img` にまとめ、実機 `A:/pc98emu/fd98_pmd.img` へ配備。
  - **発見・修正した PC-98 互換不具合 4 件**:
    1. **86 ボード `0xA460` OPNA 拡張マスク判定（`opna.c`）**: `PMD86` は `0xA460` の bit0=0 で `0x18C`/`0x18E` が `0xFF` にマスクされることを検査して 86 ボードを判別していた → `(s86_id & 1) == 0` 時は `0x18C`/`0x18E` 読出しを `0xFF` に修正し、`Int 5,Port 188H(YM2608+PCM)` として正常認識。
    2. **PC-98 拡張メモリ転送 `INT 1Fh AH=90h`＋`0000:0401` サイズ算出（`bios98.c`, `pc98emu.c`）**: `0000:0401` が 1MB 超拡張メモリ（128KB 単位）なのに `4`（512KB）固定で `ram_sz`（1152KB）を超過し、`INT 1Fh AH=90h` も未実装だったため FreeCOM `XMS_Swap` 復帰時に `Invalid Opcode` で落ちていた → `ram_sz` を `1536KB`（640KB＋拡張 512KB）へ拡張し、`0000:0401` を動的算出＋`INT 1Fh AH=90h` 実装で完全解決。
    3. **PC-98 マウスタイマー割り込み（`0x7FD9/0x7FDD/0x7FDF/0xBFDB` → IRQ 13 / `INT 15h`、`pc98.c`, `pc98emu.c`）**: `FMDSP` は起動時の CPU 計測とリアルタイムメータ更新にマウスタイマー IRQ 13 を待つ → 実装により 17 連レベルメータ・10 段鍵盤・スペアナがすべて稼働。
    4. **実時間 OPNA タイマー A/B（`pc98_opna_tick_us`）＋`text_on=0` テキスト面消去＋`F1〜F10` スキャンコード（`opna.c`, `pc98emu.c`）**: RP2350B の CPU 速度によらず正確な BPM で再生でき、FMDSP 起動時に背後の DOS プロンプトが重ならないよう修正。
  - **検証**:
    - `scripts/check_style.py` 対象 5 ファイル **0 件**、`scripts/test_pc98emu.py` **12 pass, 0 fail**、`scripts/test_cpu386_unit.py` **30 pass, 0 fail**。
    - ホスト検証: `MC OPNADEMO.MML` コンパイル完了 → `PMD86` 常駐 → `PMP OPNADEMO.M` → `FMDSP` 起動、15ch 音声（`nz=513772, peak=15288`）および 16 色リアルタイム鍵盤・17 連メータ・スペアナ描画を確認。
    - 実機 RP2350B（`build/sgx/pc98emu.sgx` image 110,504 B、304 relocations、`A:/pc98emu/fd98_pmd.img` で `demo` 実行）: **モード 4 (`CLUT4`)＋32,000 Hz 音声ストリーム＋Core 0 `ymfm` オフロード（`sub_pct=41.5%`, `busy_pct=34.9%`, `idle_pct=18.2%`）** で、表示 **`underrun=0, recover=0, late_lines=0, min_ready=17`** にて実機ライブ稼働を確認。

## 2026-12-06 OAKV（PC/AT 用リカバリ CD の FLOPPY/OAK）の吸い出しと移植の下調べ

- **目的（ユーザー指示）**: 実機の CD-ROM（`B:`、PC/AT 用リカバリ CD）から富士通の日本語 FEP「OAK」を吸い出し、PC-98 エミュレータ（`apps/pc98emu/`）向けに移植する。
- **CD の読み直し**: ディスクを入れ直したあと `MSCINFO` / 起動ログで **1 トラック（データのみ）・69,946 ブロック × 2048 B = 139,892 KB** を確認（以前の「563 MB・9 tracks」は古い TOC だった）。ISO9660 の一覧（`LIST`）は読める。
- **吸い出し**: `B:/FLOPPY/OAK/DISK1` の 18 ファイルと `B:/FLOPPY/OAK/DISK2/OASYS.DIC`（992,256 B）を `ZGET`（ZMODEM、約 20 KB/s）でホストへ取り出した。合計 1.65 MB。作業場所はリポジトリの外 `~/Project/oak_extract_2026-12-06/`（DISK1 / DISK2、試験イメージ、スタブのソース）。
- **中身**: `README.TXT` で **OAKV V1.1（日本語入力フロントエンドプロセッサ、DOS/V 版）** と確認。
  - `FJFPV.SYS` 61,984 B（FEP 本体。**同じファイルに 2 つ目のデバイス `MS$KANJI` を同居**）
  - `FJIAE.SYS` 61,376 B（変換エンジン側）、`FJOAK.SYS` 121,276 B（OAK 本体・辞書）、`FJDATE.SYS` 13,376 B（日付変換）
  - `OYAYUBI.SYS` 10,813 B（親指シフト、LE/VxD）、`WINOAKV.EXE/.DLL/.HLP`（Windows 3.1 用 IME）、`DICUTY.EXE`、`OASYS.DIC` 992,256 B
  - `.DEF` は FJFPV / FJIAE / FJDATE の環境定義（Shift-JIS テキスト）
- **ドライバの形式**: `.SYS` は MZ ヘッダ付きの「EXE 形式デバイスドライバ」。イメージ先頭（ファイル +0x200）にデバイスヘッダがあり、`$FJ$FEP` / `$FJ$IAE` / `$FJ$OAK` / `$FJ$DATE` を名乗る。FreeDOS カーネルの `LoadDevice()` は `init_DosExec(3)` で読み込むため、この形式のまま `DEVICE=` で読み込める（ホストで確認済み）。
- **ホスト（`scripts/host_cpu/run_pc98.c` + FreeDOS(98) 2HD）で分かった依存関係**:
  1. `FJFPV` は起動時に **`$IBMADSP`（DOS/V の表示ドライバ）** を `INT 21 AH=3D` で開いて確認する。無いと「ディスプレイドライバがインストールされていません」で INIT 失敗。
  2. `$IBMADSP` のスタブ（`IBMADSP.SYS`、68 B）を入れると次は **`INT 2F AX=4D00`（KKCFUNC.SYS）** を要求。無いと「KKCFUNC.SYSがインストールされていません」で INIT 失敗。
  3. `INT 2F AX=4D00` の入口は **DOS 呼び出しの中継**（`AX=3D00` で `$FJ$IAE` を開く、`AX=4400/4402` で IOCTL、`AX=3E` で閉じる）として使われている。最小スタブ（`KKCSTUB.SYS`、125 B、入口は `INT 21` へ渡すだけ）で FJFPV のこの検査は通る。
  4. その次は **EMS（拡張メモリ）**。`FJFPV` / `FJOAK` / `FJDATE` が「拡張メモリマネージャがインストールされていません」で止まる（FJOAK は「インストールは失敗しました (0500)」）。`FJIAE` は 4D00 のスタブでは足りず、別の検査（`$IAS.SYS` 2.00 以降 / `KKCFUNC$`）で止まる。
  5. `COUNTRY=81,932,\COUNTRY.SYS` を有効にしないと `INT 21 AH=63h` の DBCS 表が 0x81,0x9F にならず「DOSのバージョンが不正です」になる（FJFPV の検査）。
- **EMS の現状**: FreeDOS(98) 同梱の `386\EMM386.EXE` 2.26 は **NEC PC-98 版**だが、このエミュレータでは起動バナー直後に止まる（`HIMEMX` 併用でも同じ。`FDXMS286` では「no XMS handler found」）。EMS をどう用意するか（EMM386 のデバッグ / 自前 EMS ドライバ / エミュレータ側の INT 67h）は未決。
- **移植方式の候補**:
  - (a) **DOS/V 互換層**を用意する: `INT 10h`（VGA テキスト＋DOS/V 漢字）、`INT 16h`（PC/AT キーボード）、`INT 2F AX=4D00`、`INT 67h`（EMS）、SJIS DBCS を PC-98 上で提供し、OAKV のバイナリをそのまま動かす。表示は PC-98 テキスト VRAM へ SJIS→JIS 変換して書く。エミュレータ側（HLE BIOS）でやるか、DOS の常駐ドライバでやるかは未決。
  - (b) **FEP の移植**: `FJFPV` の `INT 10h/16h` フックを PC-98 の `INT 18h`／テキスト VRAM に付け替える。変換エンジン（FJIAE/FJOAK）はそのまま使う。
  - どちらも IBM DOS/V の `KKCFUNC.SYS` か `$IAS.SYS`（CD の `FLOPPY/DOS/DISK1..6` にある見込み）が必要。次の作業は DOS ディスクの一覧・吸い出しから。
- **注意**: この下調べの途中、ファイラーがコピー待ちの状態になったまま `LIST` を送ってしまい、`B:/` → `A:/` へ 28/60 ファイル（1,885 KB のうち 28 ファイル）をコピーしてしまった。実機が空いたら `A:/` のコピー先を確認して消す（未確認・未整理）。
- **【中止 2026-12-06 ユーザー判断】**: OAK の移植は「非常に面倒になりそう」とのユーザー判断でここで中止（再開しない）。吸い出した OAKV のファイルと試験イメージは `~/Project/oak_extract_2026-12-06/` に残置。実機 `A:/` に誤ってコピーした 28 ファイルの片付けは未実施（実機は別エージェントが使用中のため触っていない）。

## 2026-12-06 pc98emu 機能拡張（ABI 5.37 ファイル選択・軽量 OPNA・FDD/HDD R/W・Z: ネットワークドライブ・.e98・GDC・バスマウス）と FMDSP 高速化

ユーザー指示に基づき、SGX 共通ファイル選択部品と `apps/pc98emu/` の全面拡張、および実機 FMDSP フレーム落ちの原因解析と高速化を実施した（実機は別エージェント使用中のため、実機書き込み・実機確認は未実施）。

### 1. 実装内容

- **ファームウェア共通ファイル選択ダイアログ（SGX ABI 5.37、`src/sgx/sgx_file_select.{h,c}`, `src/sgx/sgx.c`, `sdk/sgx/include/sgx_api.h`, `CMakeLists.txt`）**:
  - `sgx->file_select(title, start_dir, exts, flags, out_path, out_size)` を `sgx_api_t` 末尾へ追加（ABI 5.36 → **5.37**、`docs/sgx_abi.md`・`CLAUDE.md`・SDK 写し 3 箇所 `../sgnano_doomgeneric`・`../sgnano_wav2mp3` 同期済み）。
  - モード 1・80×30 テキスト UI でドライブ切替（←/→/Tab）、フォルダ移動（Enter/BS）、拡張子フィルタ切替（F1）、ページング（PgUp/PgDn）に対応。一覧バッファ（256 件）は `pmem_alloc` で一時確保して終了時に解放する。`pc98emu.sgx` を引数なしで起動すると自動で開く。
- **超軽量ネイティブ 22.05kHz OPNA/OPN 音源（`apps/pc98emu/opna_synth.{h,c}`, `apps/CMakeLists.txt`）**:
  - 旧 `ymfm` C++ エンジン（`opna_ymfm.{h,cpp}` は撤去）は PSRAM 実行＋55.47kHz/249.6kHz 合成で Core 0 を 41.5% 占有し PSRAM バスを圧迫していた。
  - 純 C11・状態構造体約 4.2KB の 22,050 Hz ネイティブ合成エンジンへ全面置換（4OP FM 6ch 全 8 アルゴリズム・4 サンプルごと EG・フィードバック・デチューン・ステレオパン、SSG 3ch トーン/ノイズ/16 種ハードウェアエンベロープ、YM2608B ADPCM-A リズム 6ch `ym2608_rhythm_rom.h`）。ゼロウェイト SRAM 配置＋Core 0 SPSC 非同期オフロード（512 フレームリング）対応。
- **テキスト表示ホットパス高速化（`apps/pc98emu/pc98.{h,c}`, `pc98emu.c`）**:
  - TVRAM 行単位ダーティマスク（`tvram_dirty_rows` 25bit）＋セル差分シャドウキャッシュ（`g_last_tcell_cp/attr[2000]`）＋同属性 UTF-8 ラン一括描画（`sgx->text_puts`）＋`text_on=0` 時の `sgx->set_text_visible(false)`（Core 0 テキスト合成完全停止）を導入。
- **FDD 2 台 R/W 永続書き戻し＋多形式 HDD 2 台 R/W（`apps/pc98emu/disk98.{h,c}`, `bios98.c`, `pc98emu.c`）**:
  - FDD 2 スロット（`FD0`/`FD1`）: Raw/FDI は `sgx->ra_write` でイメージファイルへ即時書き戻し（`.d88`/`.nfd` は展開 RAM 上で R/W）。
  - HDD 2 スロット（`HD0`/`HD1`、`INT 1Bh` DA/UA `0x80`/`0x81`・`HD0` 1KB IPL 起動・`0000:055C..055D` 装備ビット `0x0200`）: `.hdi`（Anex86）・`.nhd`（T98-Next）・`.thd`（T98）・`.slh`（SL9821）・`.vhd`（Microsoft Fixed VHD）・`.hdd`/`.img`/`.raw`（Raw）の 6 形式に対応。`ra_read`/`ra_write` ストリーミングアクセス（256B セクタ・非 512B 境界は 512B RMW）。
- **sgnano ネイティブドライブの DOS ネットワークドライブマウント（`apps/pc98emu/netdrv98.{h,c}`, `bios98.c`, `pc98emu.c`）**:
  - DOS 4.0+/FreeDOS(98) の `INT 2Fh AX=11xxh` ネットワークリダイレクタ（`1100/01/03/05/06/07/08/09/0C/0E/0F/11/13/16/17/1B/1C/21/2E`、ボリュームラベル単独検索 `0x08` 対応）を実装。BIOS ROM `F800:1810` の 35B スタブが `INT 21h AH=52h`（LOL）と `AX=5D06h`（SDA）を取得し、CDS（88B エントリ、`flags=0xC000`）へ `Z:` 等を自動登録する。
- **`.e98` 設定ファイル＋ファイラー連動（`apps/pc98emu/cfg98.{h,c}`, `src/filer/fassoc.c`, `src/filer/fchrome.h`）**:
  - INI 形式（`fd0/fd1/hd0/hd1`, `net_drive/net_root`, `sound`, `ram_kb`, `boot`, `mouse`、相対パス解決対応）。`fassoc.c` に `e98 = A:/pc98emu/pc98emu.sgx %f` と既存 `FileTypes.cfg` 自動追記マイグレーションを追加、`FILER_REV_MINOR` 167 → **168**。
- **uPD7220 GDC コマンド＋ハードウェアバスマウス（`apps/pc98emu/egc.c`, `pc98.c`, `pc98emu.c`）**:
  - マスタ（`0x60/0x62`）・スレーブ（`0xA0/0xA2`）GDC の `RESET`/`SYNC`/`START`/`STOP`/`ZOOM`/`PITCH`/`CSRW`/`CSRR`/`MASK`/`CSRFORM`/`VECTW`/`VECTE`/`SCROLL`/`WDAT`/`RDAT` を実装。
  - PC-98 バスマウス 8255 PPI（`0x7FD9..0x7FDF`、`HC` ビット 7 立ち上がりラッチ／立ち下がりクリア、L/M/R 負論理ボタン、X/Y 4 ニブル読出）を `sgx->mouse(&ms)` のハードウェアマウスカーソルへ接続。

### 2. FMDSP フレーム落ち解析と高速化

- **ホスト 120 フレーム実測プロファイル（`FMDSP` + `PMD86` + `OPNADEMO.M`）で判明した 3 大原因**:
  1. `gvram_direct=true`（`egc=0, grcg=0`）時に `dirty_blk` がクリアできず、実変化が **127.1 B / 32,000 B（0.4%、80.8/400 行）** なのに毎フレーム **400 行全変換（32,000 回の非キャッシュ FB 書き込み）** を行っていた。
  2. `pc98_run()` が GRCG OFF 時も毎命令 SRAM `pc98_run_fast` を呼び **81%（1,784,678 / 2,202,613 回）が 0 サイクル空振り（平均 0.6 cyc/call）** していた。
  3. `pc98emu.c` の CPU スライスが `40,000` サイクルと大きく VSYNC 境界を大幅に跨ぎ、さらにフレーム境界でマウス/VSYNC 割り込みを連続実行してから描画していた。
- **対策**:
  1. GVRAM の `wr_page` を常に `NULL`（`rd_page` は直結維持）として `pc98_mem_wr` で値変化時のみ **16B 粒度 `dirty_blk[2][64]`** を立てるよう変更。`render_pc98` では `__builtin_ctz()` でダーティ 16B ブロックだけを直接 `off=y*80+bx` で変換し、キャッシュ付 PSRAM の **CLUT4 シャドウ `g_fb_shadow[2][32000]`** と比較して変化ワードのみ非キャッシュ FB（`0x15...`）へ書き出す。
  2. `pc98_run` は GRCG アクティブ時のみ `g_fast_runner` を呼び、外部タイマーモード専用の軽量ループを追加。
  3. CPU スライスを `4,000` サイクルへ細分化し、VSYNC 検出直後に最優先で `render_pc98` を実行、マウスタイマー（120Hz 等）を実時間 `dt_us` で均等分散発報するよう改善。
- **最適化後ホスト 120 フレーム検証結果**:
  - ダーティ 16B ブロック数: **113.1 / 2,000**（**17.7 倍削減**）
  - GVRAM 変換ワード数: **1,810.3 / 32,000**（**17.7 倍削減**）
  - 非キャッシュ FB 書込回数: **130.1 / 32,000**（**245.9 倍削減**）
  - フル変換との 120 フレーム全画素比較（384 万ワード）: **ミスマッチ 0**。

### 3. 検証結果と未確認事項

- `python3 scripts/check_style.py` 対象 16 ファイル: **0 件**。
- ホスト単体テスト: `scripts/test_pc98emu.py` **23 pass, 0 fail**、`scripts/test_cpu386_unit.py` **30 pass, 0 fail**、`scripts/test_pcemu.py` **9 pass, 0 fail**。
- FreeDOS(98) 実機イメージ（`fd98_pmd.img`）ホスト結合テスト: `Z:` 自動マウント後の `DIR Z:`（ボリュームラベル `SGNANO`）・`TYPE Z:\HELLO.TXT`・`ECHO > Z:\OUT.TXT`・`MKDIR Z:\SUB98`・`REN`・`DEL`・`RMDIR` 全通過、`opna_synth` 22.05kHz での `PMD86 + OPNADEMO.M + FMDSP` 稼働（`nz=214530, peak=9083`）を確認。
- ARM Cortex-M33 クロスコンパイル: `ninja -C build pc98emu` → **`build/sgx/pc98emu.sgx`（image 126,536 B、424 relocations、警告 0）**、および変更したファームウェア 3 ファイル（`sgx_file_select.c`・`sgx.c`・`fassoc.c`）の個別オブジェクトビルド（警告 0）を確認（`src/midi/midi_usb_host.c` は別作業の TinyUSB 変更でコンパイル不可のためフルリンクは保留）。
- **未確認（実機空き次第実施）**: ファームウェアのフルビルド・SWD 書き込み、実機 RP2350B での引数なし `file_select` UI・`.e98` ファイラー連動起動・`Z:` 読み書き・FDD/HDD 書き戻し・バスマウス操作・軽量 `opna_synth` の実音 & `CORESTAT` 計測・FMDSP フレーム落ち解消の目視確認。サンプル設定 `build_tools/pc98/{pmd,mori}.e98` は準備済み。

### 4. リファクタリング・ゼロウェイト SRAM 配置・PSRAM 断片化防止・`cppcheck` 0 件化（同日追記）

実機が別エージェント使用中の間に、`apps/pc98emu/` 全体のメモリ配置・ホットパス・静的解析を精査して以下を実施した。

- **ゼロウェイト SRAM 配置（コード＆データ両方、残余 16 KB 安全ガード `PC98_SRAM_KEEP` つき）**:
  1. **`pc98_machine_t` 本体の軽量化と SRAM 配置（`pc98.h`, `pc98.c`, `bios98.c`, `opna.c`, `pc98emu.c`）**: 巨大な `rom[98304]`（96 KB）と `pcm86_fifo[32768]`（32 KB）を外部ポインタへ分離し、`pc98_machine_t` 本体サイズを **135,048 B → 約 4 KB（ARM 32-bit。`.bss` は 159,080 B → 32,240 B、-126.8 KB / 80% 削減）** へ縮小。`cpu386_t`（`regs`/`eip`/`eflags`/`rd_page`/`wr_page`）・`vid`（`dirty_blk`）・`pic`/`pit`/`opna` 本体を丸ごと `sgx->sram_alloc` へ配置（不足時は PSRAM アリーナへ自動フォールバック）。
  2. **`opna_synth_t` の合成テーブル完全 SRAM 内蔵（`opna_synth.c`）**: `k_qsin256`（512 B）・`k_exp64`（128 B）・`k_eg_inc`（64 B）・`k_ssg_vol`（32 B）の計 736 B を SRAM 構造体内へ内蔵し、Core 0 FM/SSG 合成中の PSRAM `.rodata` 参照（従来 48 回/サンプル）を **0 回** へ削減。レジスタキュー要素も 32-bit パック化。
  3. **SRAM 純粋リーフ実行エンジン `pc98_run_fast` の FMDSP＋森ベンチ両対応拡張（`pc98.c`, `pc98emu.c`）**: `PUSH/POP r16`・`INC/DEC r16`・`MOV r,imm/r/mem`・`CMP [DS:disp16],imm8`・`ADD/SUB/CMP/AND/OR/XOR/TEST`・`JC/JNC/JZ/JNZ/JS/JNS`・`JMP/CALL/RET`・`SHL/SHR/ROR`・直接 GVRAM `STOSB` を純粋リーフで追加。同一セクション番兵 `pc98_run_fast_sentinel`＋`pc98_run_fast_size()` で実サイズ（ARM **4,096 B**、`objdump -dr` で `R_ARM_*` **0 件**・`bl/blx/tbb/tbh` **0 件**確認）を正確に確保して SRAM 実行。
     - ホスト FMDSP 120 フレーム実測: SRAM 実行サイクル **`1,372,709 → 4,958,133`（3.6 倍増、総サイクルの過半数 51%）**、`cpu386_step` 呼び出し回数 **`2,202,552 → 1,366,226`（38% 削減）**、16B 差分＋CLUT4 シャドウで GVRAM 変換 **18.1 倍削減**（`1,772.0 / 32,000`）・非キャッシュ FB 書込 **252.1 倍削減**（`126.9 / 32,000`）・384 万ワード完全一致（ミスマッチ 0）。
  4. **CLUT4 変換 LUT のスタック常駐＋重複排除（`pc98emu.c`）**: `pack_clut4_word()` に共通化し、32 B LUT をスタックローカルへ展開。
- **PSRAM アリーナ断片化防止（`pc98emu.c`）**:
  - `ram`・`tvram`・`gvram`・`rom`・`pcm86_fifo`・`fb_shadow[0..1]`・`net_pool`（検索配列事前確保）・フォールバック `pc` を **`sgx->psram_alloc(total, 64u)` の単一連続確保 1 回**へ統合し、`goto cleanup` の単一経路で `sgx->psram_free` 1 回にて全返却。
  - `.e98` 読込と HDD ヘッダ判定は 8 KB 静的スクラッチ `g_io_scratch` を共用して一時 `malloc`/`free` を **0 回**化。
  - FDD 読込（`load_fdd_slot`）は `sgx->psram_alloc` 直接確保とし、`.fdi` は `memmove` によるインプレース詰めで二重確保（1.26 MB × 2）と巨大 `free` 穴を撲滅。
- **品質・静的解析検証**:
  - `cppcheck --enable=warning,style,performance,portability --std=c11 --inline-suppr --suppress=constParameterCallback`（`apps/pc98emu/` + `src/sgx/sgx_file_select.{h,c}` 全 12 ファイル）: **warning 0 / error 0 / style 0 / performance 0 / portability 0**（全件解消）。
  - `python3 scripts/check_style.py` 対象 16 ファイル: **0 件**。
  - ホスト試験: `test_pc98emu.py` **23/23**、`test_cpu386_unit.py` **30/30**、`test_pcemu.py` **9/9**、`run_pc98.c` コンパイル OK、FreeDOS(98) ホスト結合試験（`Z:` 全操作＋`opna_synth`＋FMDSP）全通過。
  - ARM ビルド: `build/sgx/pc98emu.sgx`（image **129,928 B**, `.bss` **32,240 B**, 427 relocations、警告 0）。実機検証は空き次第実施。

## 2026-12-07 `pc98emu` 実機検証・OPNA テンポ乱れ修正（`cpu386.c` 割り込み取りこぼし＋サンプル同期合成）

- **実機（RP2350B）での当初確認**:
  - `5e231e16` ファーム書き込み（`SRAM_FREE_BYTES=185,043 B`、`check_cores.sh`: `ok`）後、引数なし `pc98emu.sgx` で ABI 5.37 共通ファイル選択画面の起動・ESC 終了（`code 0`）、ファイラー `.e98` 関連付け起動（`[assoc] A:/pc98emu/pmd.e98 -> A:/pc98emu/pc98emu.sgx`）、`Z:` ネットワークドライブのファイル作成（`NETTEST.TXT` 6 B 作成確認→削除済み）・削除を確認。
  - FMDSP 稼働時の負荷は最適化前 `idle_pct=18.2%` / `sub_pct=41.5%` → 最適化後 `idle_pct=54.9〜60.0%` / `sub_pct=16.7〜18.6%` / `underrun=0` / `late_lines=0` へ大幅に改善したが、ユーザーから「曲のテンポがぐちゃぐちゃ」との指摘。
- **テンポ乱れ・2 倍速の原因（3 件すべて特定）**:
  1. **最重要（`apps/lib/cpu/cpu386.c` L3251-3252）**: `cpu386_step()` が `c->int_ack(c->ctx)`（`pc98_int_ack`）を呼んだ**直後**に `c->irq_level = false;` を書いていたため、PIT（IRQ 0）・VSYNC（IRQ 2）・マウス（IRQ 13）と OPNA（IRQ 12）が同時発生した際、`pc98_int_ack` 内の `pic98_update()` が後続 IRQ 12 用に立てた `irq_level = true` を直後に消していた。ホスト再現で、FMDSP 無しの DOS プロンプト単体でも 6 ティック拍が 5〜11 ティック（45〜98 ms）へ乱れることを確認。
  2. **非同期合成のタイムスタンプ欠如＆無音差し込み（`opna_synth.{h,c}`, `opna.c`, `pc98emu.c`）**: Core 0 が 256 サンプル（11.61 ms）単位でタイムスタンプ無し一括合成し、`pcm_q` 残量不足時に無音を差し込んでいた。また PMD86 の常駐 ISR（IRQ 12 入口でスレーブ PIC `imr |= 0x10` マスク→全チャネル演算→出口で `imr &= ~0x10` 復帰）を途中で打ち切っており、`HLT` 時の `wait_frames(1)` も 16.67 ms 遅延を生んでいた。
  3. **デモ曲 `OPNADEMO.MML` の PMD 仕様誤認（2 倍速）**: PMD の `t` コマンドは「48 クロックの 1 分間回数」（`PMD86.COM` 0x3c5b: `0x112C (4396) / BPM`）であり、既定解像度 `C96`（4 分音符 = 24 クロック、2 分音符 = 48 クロック）では `t138` が 276 BPM（2 倍速）になる。IRQ 取りこぼし修正で本来の 2 倍速が露呈したため、`build_tools/pc98/fd98_pmd.img` 内の `OPNADEMO.MML` / `OPNADEMO.M` を `t69`（`0x45` → `TB=193`、`137.6 BPM`）へ修正。エミュレータ側の YM2608B Timer B 周期（`288.4615 µs × (256 - TB)`）は PC-9801-86 実機通り正常。
- **修正内容**:
  - `apps/lib/cpu/cpu386.c`: `c->irq_level = false;` を `c->int_ack(c->ctx)` 呼び出し前に移動。
  - `apps/pc98emu/opna.c` / `pc98.h`: YM2608B 7.9872 MHz の厳密有理数比（誤差 0 ppm）の `pc98_opna_samples_to_next_irq()` / `pc98_opna_tick_samples()` を追加し、`0x27` の 0→1 立ち上がり時のみカウンタをリロード。
  - `apps/pc98emu/opna_synth.{h,c}`: `reg_q` を 512 件（各書込に 22050 Hz サンプル時刻付き）・`pcm_q` を 1024 フレームへ拡張し、Core 0 が `target_samp` まで書込の厳密なサンプル境界で分割合成する方式へ移行。`pump_audio()` は `pcm_q` 実在庫分のみ出力して無音差し込みを廃止。
  - `apps/pc98emu/pc98emu.c`: ハードウェア DAC（22050 Hz、実機 `adv=22051/s` 確認）消費量にロック（目標バッファ `1408` フレーム ≒ 64 ms）して OPNA タイマーをサブステップ進行し、IRQ 12 発報時は `(status & 3) || (pic[1].imr & 0x10)` の間サンプル時刻を固定して PMD86 ISR を完走。`HLT` 時は `500 µs` 待機へ変更。
- **検証結果**:
  - **ホスト**: `PMD86 + OPNADEMO.M`（FMDSP あり／なし両方）で 40 拍中 40 拍すべて **`109.02〜109.07 ms`（138 BPM 16 分音符、誤差 ±1 サンプル = ±0.045 ms）**。`test_cpu386_unit.py` **30/30**、`test_pc98emu.py` **23/23**、`test_pcemu.py` **9/9**、`check_style.py`（`apps/pc98emu/*` 15 ファイル）**0 件**、`cppcheck`（`opna.c`/`opna_synth.c`/`pc98emu.c`）**0 件**。
  - **実機（RP2350B）**:
    - `A:/pc98emu/pmd.e98` → `DEMO`（PMD86 + OPNADEMO.M + FMDSP）: `sram(pc=1 fast=1 synth=1)`、`CORESTAT` `idle_pct=54.9%` / `busy_pct=21.4%` / `sub_pct=18.6%`、`COUNTS` `underrun=0` / `late_lines=0` / `fifo_stall` 増加 0。ユーザー聴感確認 **「いい感じでテンポがあってます」**。
    - `A:/pc98emu/mori.e98` → `masl -e0 mb`（森ベンチ + 86 PCM 22050 Hz）: `sram(pc=1 fast=1 synth=1)`、`CORESTAT` `idle_pct=60.8〜60.9%` / `busy_pct=32.3〜32.4%` / `sub_pct=2.3〜2.4%` / `pair_max=51` / `mode=CLUT4`、`COUNTS` `underrun=0` / `late_lines=0` / `fifo_stall` 増加 0。F12 で正常終了（`code 0`）。
  - **未確認**: 実機での `.hdi`/`.nhd`/`.thd`/`.slh`/`.vhd` HDD 起動および USB マウス実移動による PC-98 バスマウス操作。
  - **【追記 2026-12-07 音量調整】**: ユーザー指摘により `apps/pc98emu/opna_synth.c` の YM2608B 全体出力（FM 6ch＋SSG 3ch＋ADPCM-A リズム 6ch）を +50%（`1.5 倍`: `l + (l >> 1)`）へ引き上げ。ホスト `OPNADEMO.M` 計測で `peak=11540 (35.2% FS)` / `rms=1776 (-25.3 dBFS)` / `clips=0 / 176000`、`check_style.py` 0 件、`cppcheck` 0 件、`test_pc98emu.py` 23/23 PASS。実機 `A:/pc98emu/pc98emu.sgx` へ反映済み。
  - **【追記 2026-12-07 森ベンチ高速化・400Hz PIT 取りこぼし修正】**: ユーザー報告「森ベンチは計測に入るまでが長い・計測自体が遅い・結果が約 40 枚/秒と表示されるが本当か」を調査し、2 件の原因を特定・修正した。
    1. **PIT ch0 400Hz 発報取りこぼし（`apps/pc98emu/pc98emu.c`）**: `MASL.EXE` (`masl -e0 mb`) は 8253 PIT ch0 を `pit_reload[0]=6144`（`2,457,600 / 6,144 = 400.0 Hz`）に設定するが、従来は 60 Hz の VSYNC 時に `while (pit_rem >= 60)` で CPU を挟まずに 6〜7 回連続 `pc98_raise_irq(pc, 0)` を呼んでいたため、`pic[0].irr` が上書きされて実質 **60 Hz（1/6.67 速）** に落ちていた。これにより計測前の待ち・計測時間とも 6.67 倍に延び、かつ実速度（約 6 枚/秒前後）が 400Hz 計時基準で **約 6.67 倍水増し（≒ 40 枚/秒）** されていた。PIT ch0 を 1 ms 実時間ループ（`dt_us >= 1000u`）へ移設し、2.4576 MHz 厳密積算（`pit_clk_acc += dt_us * 2457600ull`、上限 1000 Hz、連続発報時は間に `pc98_run(pc, 2000u)` を挟んで ISR 消化、`HLT` 時も `pit > 60Hz` なら `500 µs` 待機）へ修正。
    2. **SRAM 純粋リーフ実行エンジン `pc98_run_fast` の森ベンチ向け拡張（`apps/pc98emu/pc98.c`）**: ホストプロファイルで森ベンチの SRAM 実行率が 56.1%（`cpu386_step` 1,537,098 回/3s）だったため、最頻命令（`MOV ES,r16`、`ES: TEST [BX],imm8`、`CS: MOV AX,[disp16]` / `MOV DS|ES,[disp16]` / `INC|DEC [disp16]`、`DS: MOV r8,[BP+disp8]`、`CMP [DS:disp16],simm8`、`ADD/OR/AND/SUB/XOR/CMP r16,imm16`、`Jcc rel8` 全 14 種、`OUT DX,AL` の `0xA46C` 86 PCM FIFO・`0x7C`/`0x7E`、`AND AL,imm8`、`ADD/SUB/CMP AX,imm16`、`CBW`/`CWD`、`TEST r8,imm8`、`SBB r8,r8`）を純粋リーフへ追加。
    - **検証結果**:
      - **ホスト**: 森ベンチ描画ループ（`t=8..12s`）の SRAM 実行率 **`56.1% → 98.2%`**、`cpu386_step` 呼び出し回数 **`1,537,098 回/3s → 48,192 回/4s`（約 42 倍削減）**、平均連続実行 `376.5 cyc/call`、86 PCM `OUT 0xA46C` 低速落ち `97,714 → 0`。`test_pc98emu.py` **23/23 PASS**、`check_style.py`（`pc98.c`/`pc98emu.c`）**0 件**、`cppcheck`（`pc98.c`）**0 件**。
      - **ARM ビルド**: `build/sgx/pc98emu.sgx`（image `141,072 B`、533 relocations）、`.text.pc98_sram_fast` **`6,312 B`**（`arm-none-eabi-objdump -dr` で `R_ARM_*` **0 件**、`bl/blx/tbb/tbh` **0 件**確認）。
      - **実機（RP2350B）**: `A:/pc98emu/pc98emu.sgx` 更新後に `mori.e98` → `masl -e0 mb` 起動、`sram(pc=1 fast=1 synth=1)`、`COUNTS` `underrun=0` / `late_lines=0` / `fifo_stall` 増加 0、`CORESTAT` `idle_pct=60.5%` / `busy_pct=32.5%` / `sub_pct=2.8%` / `pair_max=52` / `mode=CLUT4` を確認。正確な 400Hz 基準での最終ベンチ表示値（枚/秒）はユーザー目視確認待ち。
      - **【追記 2026-12-07 実機目視確認】**: ユーザー確認により、正確な 400Hz 計時での森ベンチ結果は **8 枚/秒**（従来の水増し約 40 枚/秒 ≒ 実速度 ~6 枚/秒 × 6.67 から実力値へ正常化＋高速化）、FMDSP（+50% YM2608B 音量含む）も良好と確認。
  - **【追記 2026-12-07 起動時「ピポッ」＋メモリカウント演出】**: ユーザー指示により `apps/pc98emu/pc98emu.c` に `post_feed_pipo()` / `run_pc98_post()` を追加。`pc98_reset()` 直後に 22050 Hz オーディオストリームで PC-9801 伝統の **2000 Hz (100 ms) → 1000 Hz (100 ms)** 矩形波「ピポッ」起動音（前後 32 サンプルのソフトランプ付き・無音 113 ms で完全再生後に即時 `stream_close`）を鳴らしつつ、画面 0 行目に `MEMORY 640KB` → `+ 拡張KB OK`（既定 1536 KB 時は `MEMORY 640KB + 512KB OK`）を約 0.85 秒でカウントアップ表示し、最終行を PC-98 TVRAM 0 行目へ残して 1 行目から IPL 起動へ移行する。F12 / 停止要求時は即座に中断可能。`check_style.py` 0 件、`cppcheck` 0 件、`test_pc98emu.py` 23/23 PASS、`build/sgx/pc98emu.sgx`（`134,544 B`）を実機 `A:/pc98emu/` へ転送して検証済み。
  - **【追記 2026-12-07 α3（ABI 5.36）＋α4（ABI 5.37）両対応バイナリ化】**: ユーザー指示により `sdk/sgx/sgx_crt0.c` に `#ifndef SGX_APP_ABI_MINOR`（既定 `SGX_ABI_MINOR`）を追加し、`apps/CMakeLists.txt` で `pc98emu` に `DEFINES SGX_APP_ABI_MINOR=36` を設定。さらに `apps/pc98emu/pc98emu.c` に α3（ABI 5.36）向けの軽量内蔵ファイル選択 `fallback_file_select()`（`g_io_scratch` 共用・追加 `.bss` 0 B・フォルダ移動対応）を追加し、α4（`abi_minor >= 37`）ではファーム共通 `sgx->file_select`、α3（`abi_minor == 36`）では内蔵ファイル選択へ自動切替する 1 バイナリとした。`build/sgx/pc98emu.sgx`（`137,940 B`、image `136,096 B`、`.bss 32,240 B`、461 relocations、ヘッダ **ABI 5.36**、`.text.pc98_sram_fast` `6,312 B` 0 relocs / 0 calls、`check_style.py` 0 件、`cppcheck` 0 件、`test_pc98emu.py` 23/23 PASS）。実機（他エージェント使用中のため未転送・α3 実機起動は未確認）。
    - **【追記 2026-12-07 実機検証（α4 ファーム上）】**: `A:/pc98emu/pc98emu.sgx`（`137,940 B`、`ABI 5.36` ヘッダ）へ転送し 3 試験を実施して全通過。(1) 引数なし起動で ABI 5.37 の `sgx->file_select` が開き ESC で `code 0`（1.800 秒）でファイラー復帰、(2) `pmd.e98` → ピポッ＋メモリカウント → `DEMO`（`sram(pc=1 fast=1 synth=1)`、`COUNTS` `underrun=0` / `late_lines=0` / `fifo_stall` 増加 0、`CORESTAT` `sub_pct=17.3%`、F12 `code 0`）、(3) `mori.e98` → ピポッ＋メモリカウント → `masl -e0 mb`（`COUNTS` `underrun=0` / `late_lines=0` / `fifo_stall` 増加 0、`CORESTAT` `idle_pct=50.6%` / `busy_pct=43.7%` / `sub_pct=1.9%` / `pair_max=56` / `mode=CLUT4`、F12 `code 0`）。未確認: α3 実ファーム上での `fallback_file_select()` 実機起動。

## 2026-12-07 pcemu で日本語 Windows 3.1（DOS/V）を起動する試し

- **目的**: `apps/pcemu` 上で CD の `BACKUP/WINDOWS`（日本語 Windows 3.1）を VGA で動かす。まず標準モード（`WIN /S`）、次に `../fdosw31` の WIN31SUPPORT カーネルで 386 拡張モード（`WIN /3`）。
- **DOS/V 環境**: FreeDOS/V 珠洲版（`fdos0138.lzh`）の `FONTNX.EXE` / `DISPVB.EXE` / `VESAPAT.EXE` / `FONTN.INI` / `04GZN16X.FNT` / `GURI19X.FNT` を `C:\DOSV` に置き、`FDCONFIG.SYS` で `DEVICE=` する。**`VESAPAT.EXE /JP` が日本語モード判定に必要**（これが無いと `WIN` が「Japanese Windows Cannot run on English mode」で止まる）。
- **ブート構成**: `../fdosw31/dist/bin/KERNEL.SYS`（WIN31SUPPORT、DOS 6.22 報告）+ Microsoft `HIMEM.SYS` 3.07 + `SHARE.COM`。`DOS=HIGH` でカーネルを HMA へ移すと conventional の空きが **108K 使用 → 64K 使用（576K 空き）** になった。
- **結果**:
  - **標準モード `WIN /S`**: 日本語モード判定を通り、**Windows 3.1 のスプラッシュ（640x480 16 色、VGA mode 12h）まで表示**。GUI は出ず、保護モード（`CS=0053`、CR0.PE=1）で停止する。286 保護モードの TSS スタック切替が未実装なのが原因と推定（未確認）。
  - **386 拡張モード `WIN /3`**: `WIN.COM` が `WIN386.EXE` を DOS EXEC するが、WIN386 の MZ スタブがメモリに残らず、`WIN.COM` が **exit code 255** で終了する。DOS EXEC のメモリ不足（WIN.COM が 640KB を確保した後の空きが 40KB 未満）と推定（未確認）。
  - **FreeDOS/V の古いカーネル（2035a）**: INT 13h AH=42 の DAP を far ポインタとして扱えず、`illegal partition table` で C: を読めなかった。pcemu の DAP 解釈を直すと **C: HD1（63MB）を認識**した。
- **pcemu の修正**:
  - `apps/lib/cpu/cpu386.c`: `SALC`（0xD6、FONTNX が使用）、**486SX 相当**（`CR0.EM=1`、FPU 命令 0xD8〜0xDF で `INT 7` を発報）、CPU ID を 0x0404 に。
  - `apps/pcemu/bios.c`: INT 13h AH=42/43 の DAP バッファを「オフセット:セグメント」の far ポインタからリニアへ変換。
  - `apps/pcemu/pc.c`: HDD のシリンダ数を端数切り上げ（古い FreeDOS カーネルの `illegal partition table` 対策）、CPU ID 486SX。
- **試し**: `scripts/test_pcemu.py` **9/9**、`scripts/check_style.py`（3 ファイル）**0 件**。
- **未確認**: Program Manager の表示、標準モードの保護モード停止の原因（286 TSS のスタック切替）、386 モードの WIN.COM/WIN386 EXEC のメモリ不足の原因。実機は別のエージェントが使用中のため、今回はホストのエミュレータだけで試した。
- **【追記 2026-12-07 286 TSS 実装】**: `apps/lib/cpu/cpu386.c` に 286/386 TSS の特権スタック切替を追加した。割り込み先 CS の DPL が CPL より小さいとき、286 TSS は `+2` の SP0 と `+4` の SS0、386 TSS は `+4` の ESP0 と `+8` の SS0 を使い、旧 SS:SP を新しいスタックに積んでから FLAGS/CS/IP（とエラーコード）を積む。IRET は戻り先 CS の RPL が CPL より大きいとき、フレームの続きの SP/SS を戻す。標準モードの `WIN /S` で、ring 3 の `mov ds, [disp16]`（selector 0xC8、286 TSS の TR=0x0088/limit=0x2B、SP0=0x30B8/SS0=0x0068）の #GP が ring 0 のハンドラへ届くことを確認した。ただし GUI はまだ出ず、スプラッシュのまま（表示/グラバー側の未確認が残る）。
- **【追記 2026-12-07 386 モードの WIN.COM メモリ】**: `DOS=HIGH` で conventional を 576KB 空きにすると、`WIN386.EXE` の MZ スタブが **0x139E** にロードされ（ファイル 0x400 のゼロ列と一致）、W3 イメージが **0x0028:0x8028009A** の 32 ビット保護モードで動くところまで進んだ。WIN.COM の 640KB 確保後の 40KB の隙間の問題は `DOS=HIGH` で解消。ただし VMM は 0x8028009A のループに留まり（1M サイクルごとのサンプル 64 個がすべて同じ）、GUI は出ない。V86 モード/VMM 初期化が次の未確認。
- **486SX の範囲**: CPU ID 0x0404、`CR0.EM=1`、FPU 命令で INT 7 まで。486 固有命令（BSWAP / CMPXCHG / XADD / INVD / WBINVD / INVLPG）は未実装で、コアは 386 の命令セットのまま。
- **【追記 2026-12-07 V86 実装】** `apps/lib/cpu/cpu386.c` に V86 の入口を追加した。
  - V86 の `INT n` / `INT3` / `INTO` は IDT のゲート DPL に弾かれて **#GP(13)** にし、VMM の #GP ハンドラに実モードの INT をエミュレートさせる（保存 IP は INT 命令の先頭）。
  - V86 の `HLT` / `CLI` / `STI`（IOPL<3）は **#GP**。
  - V86 の `IN` / `OUT` は TSS の I/O 許可ビットマップ（`tr_base + 0x66` のオフセット）を見て、許可ビットが 1 なら **#GP**。
  - V86 へ戻る `IRET` は、EFLAGS の VM をセグメント読み込み**前**に立て、外側の SS:SP を戻してから CS/SS を実モードベース（`sel << 4`）で読む。
  - 286/386 TSS の特権スタック切替の **DPL の取り出しを修正**（`acc & 3` は型ビット。正しくは `(acc >> 5) & 3`）。この修正で CPU ユニットテストが **30/30** に戻った。
- **【追記 2026-12-07 W3 ローダーの詰まり】** 386 モードは `WIN386.EXE` の MZ スタブが **0x139E** にロードされ、W3 イメージの **0x8028009A** へジャンプする。しかし `0x8028009A` は W3 ヘッダのオブジェクト表付近（本来の WIN386 オブジェクトは **0x7000**）で、CPU は 16 ビットのデータ列を実行してループする。`EFLAGS.VM=0` なので V86 には入っていない。W3 ローダーのエントリ計算（オブジェクト表の読み方）を追う必要がある。
- **【追記 2026-12-07 実機】** `scripts/build.sh` → `scripts/flash_swd.sh` で `build/sgnano.elf` を書き込み、**Verify OK**、`scripts/check_cores.sh` **ok**。実機は新しい CPU コア（286 TSS / V86 / 486SX 相当）で動いている。Windows の画像は実機の A: にまだ置いていない。
- **【追記 2026-12-07 W3 ローダー追跡】** `WIN386.EXE` のスタブは **0x1016** にロードされ、MZ 入口 `0x225A` から main **0x1ADA** へ。main は `DI/BX/CX` で W3 のオブジェクト表を処理し、W3 イメージの VMM（**0x80006CAF** → **0x80282D5B**）へ到達した。`0x8028009A` は W3 イメージの入口であり、**ローダー自体は動作している**。VMM は **16 ビット保護モード**（EFLAGS.VM=0）で `0x80282D80` のコピーループを実行中で、GUI はまだ出ていない。次は VMM/VxD/表示側。

## 2026-12-07 486DX の x87 と Pentium Pro までの CPU（pcemu）

- **x87（`apps/lib/cpu/cpu386.c` の `x87_exec`）**: 486DX 用の FPU を実装した。ホスト（x86）では `long double`（80-bit）をそのまま使い、RP2350 では `long double`（M33 では double）に近似する。80-bit のソフト実装はまだ入れていない。
  - 入れた命令: `FLD/FST/FSTP`（m32/m64/m80）、`FILD/FIST/FISTP`（m16/m32/m64）、`FBLD/FBSTP`、`FADD/FSUB/FMUL/FDIV` と P 形式、`FCOM/FCOMP/FCOMPP`、`FUCOM/FUCOMP`、`FCOMI/FUCOMI`（ZF/PF/CF 設定）、`FCMOVcc`、`FTST/FXAM`、`FCHS/FABS/FSQRT/FRNDINT/FSCALE`、`FSIN/FCOS/FSINCOS`、`F2XM1/FYL2X/FYL2XP1/FPTAN/FPATAN`、`FPREM/FPREM1`、`FXTRACT`、`FLDCW/FNSTCW`、`FNSTENV/FLDENV`、`FNSAVE/FRSTOR`、`FNINIT/FCLEX`、`FNSTSW AX`、`FFREE/FFREEP`。
  - `CR0.EM/TS` が立っているときは従来どおり **INT 7**（486SX / WIN87EM の経路）。
- **486 の整数命令**: `BSWAP`、`CMPXCHG`、`XADD`、`INVD`、`WBINVD`、`INVLPG`（TLB なしのため何もしない）。
- **486DX / Pentium のモデル**: `cpu386_set_model()` と `CPU386_MODEL_*` を追加。`pc_set_cpu_model()` で pcemu から選ぶ（既定は 486SX）。`CPUID` はベンダー "GenuineIntel"、leaf 1 で型番と機能ビットを返す。486SX は FPU ビット 0、486DX は FPU、Pentium は TSC/MSR/CX8 など、P6 は PAE/PGE/MTRR/SEP/CMOV を立てる。
- **Pentium**: `RDTSC`、`RDMSR/WRMSR`（TSC と SYSENTER の MSR）、`CMPXCHG8B`。**Pentium Pro**: `CMOVcc`、`SYSENTER/SYSEXIT`、PAE の 3 段ページング（4KB / 2MB ページ）、CR4（PSE/PAE など）。PSE の 4MB ページも入れた。
- **試し**: `scripts/test_cpu386_unit.py` **70/70**（486DX の CPUID、BSWAP/CMPXCHG/XADD、CMPXCHG8B、RDTSC、CMOV、x87 の FNSAVE/FRSTOR・FBLD・FCOMI、PAE を含む）、`scripts/test_pcemu.py` **9/9**、`scripts/test_pc98emu.py` **23/23**、`scripts/test_cpu8086_unit.py` **108/108**、`scripts/check_style.py`（cpu386.c/h・pc.c/h）**0 件**。
- **Windows 3.1 のホスト診断**: 486DX で `WIN /3` を走らせると、FreeDOS 起動 → Windows のスプラッシュ（mode 12）→ VMM がページング有効（`CR0=80000011`）で `0x805E1001` に停止（HLT）するところまで、486SX と同じ結果だった。**GUI はまだ出ない**（表示 VxD / VGA ドライバの初期化が未解決）。ただし `x87.fop` を見ると最後の x87 命令は **0xDA** で、**Windows 3.1 が x87 命令を実行している**ことは確認できた（90M サイクル時点）。
- **未確認・残り**:
  - 実機 RP2350 でのビルド・書き込み・動作（実機は別のエージェントが使用中のため触っていない）。`sqrtl` などのために `CMakeLists.txt` の `target_link_libraries(sgnano ...)` に `m` を足した。
  - M33 の 80-bit 拡張精度（いまは double 近似）。DCP / 単精度 FPU への振り分けは未実装。
  - MMX（Pentium MMX / P55C）は **Pentium Pro の範囲外**として入れていない。必要になったら `0F 6x/7x` と `0F D1..FE` を追加する。
  - Windows 3.1 の表示（標準モード・386 モードともスプラッシュのまま）。

### 2026-12-07 追記: Windows 3.1 の表示が止まる場所

- 486DX で `WIN /3` を 90M サイクルまで走らせると、VMM は `CR0=80000011`（PG/PE/ET）で動き、`x87.fop=00DA`（x87 命令を実行）まで確認できる。しかし画面はスプラッシュ（mode 12）のままで、`VGA.DRV` の resource 文字列 "VGA Color Display" は RAM に見つからない。`KRNL386` は動いているが、`USER.EXE` / `GDI.EXE` の読み込みまで進んでいない可能性がある。
- **VGA BIOS ROM を追加**: `apps/pcemu/bios.c` が `C000:0000` に 16KB の最小 VGA BIOS ROM（`55 AA`、サイズ 0x20、`INT 10h` へ渡す入口、チェックサム）を置くようにした。ホストの Windows 3.1 では画面は変わらなかった（VGA.DRV はまだ読み込まれない）。
- **VxD / サウンドの切り分け**: `SYSTEM.INI` の `device=vkkfncd.386` / `viasd.386` / `vddd.386` をコメントアウトすると VMM の停止位置が変わる（`CS:EIP=0028:33F36EC9`）が、GUI は出ない。`drivers=mmsystem.dll` をコメントアウトしても変わらない。日本語 VxD とサウンドは主因ではない。
- **次**: KRNL386 の初期化で `USER.EXE` / `GDI.EXE` / `VGA.DRV` のどれまで進むかを、ローダの呼び出し（NE ローダ / VxD の Device_Init）を追って確かめる。表示 VxD の `Enable` が呼ばれているかも見る。

### 2026-12-07 追記: 実機で Windows 3.1 のスプラッシュまで到達

- **ファーム**: クリーンな HEAD（`d6528f33`）に今回の CPU 変更を入れた `sgnano.elf` を `scripts/flash_swd.sh` で書き込み、**Verify OK**。`scripts/check_cores.sh` は **ok**。
- **A: の準備**: WDC 267.3GB の USB HDD（exFAT）。Windows 3.1 入り HDD 64MB を gzip した 13,583,891 B を **1MB ずつ 13 個**に分け、`sz -b -L 512 -l 512` で送って `JOIN`。`gzip -d` で **67,108,864 B** の `hdd_win64.img` に展開した。FDD は `fd14_386.img` 1,474,560 B（md5 `662b70c36175fadf69322e2014d6a079`、ホストの像と一致）。
- **`pcemu.epc`**: `ram_kb=2048`、`cpu=486dx`、`fd0=fd14_386.img`、`hd0=hdd_win64.img`、`boot=fd0`。**4MB にすると PSRAM の確保に失敗して pcemu が終了**した（実行 3.9 秒）。2MB で動く。
- **直した不具合 1（ブート）**: `apps/pcemu/pcemu.c` の `sgx_disk_rd` が `sgx->ra_read` の戻り値を 512 と比べていた。`ra_read` は **0 = 成功**のエラーコードを返すので、実機ではどのセクタ読みも失敗し、BIOS が **No bootable disk** になっていた。`ra_write` と同じく 0 で判定するよう修正（`2fd0fbf2`）。ホストのランナーは自前の `rd_disk` を使うため気づかなかった。
- **直した不具合 2（色）**: `dac_to_rgb555` が R を上位・B を下位に詰めていたが、ファームの RGB555 は B が上位・R が下位（`rgb()` / `RGB` マクロと同じ）。Windows 3.1 のスプラッシュで赤と青が入れ替わっていた。`sgx->rgb()` に 6 ビット DAC を 0..255 へ広げて渡すよう修正（`ad597735`）。**Windows ロゴの色が正しくなったことを実機で確認**。
- **到達**: 実機の pcemu（486DX / 2MB）で FreeDOS の FreeCom プロンプト → **USB キーボード**から `win` → **Windows 3.1 のスプラッシュ**（色は修正後）まで確認した。**GUI はまだ出ない**（スプラッシュのまま。ホストと同じ表示側の停止）。
- **残り / 未確認**:
  - **UART からキーを送ると pcemu が終了する**（`w` 1 文字でも終了。USB キーボードでは動く）。停止フラグか UART キーの扱いを追う。
  - 4MB の RAM を確保できない（2MB で動く。PSRAM の連続した空きの問題）。
  - `SHOT` は PSRAM 不足で保存できない（pcemu 実行中）。
  - 日本語 Windows のメニュー・フォント・IME、GUI の安定性、マウスはこれから。
  - A: の `pcemu.sgx` はキー診断ログ入りの一時ビルド。リポジトリの `pcemu.c` は診断を外した状態。

### 2026-12-07 追記: GUI が出ない原因のホスト切り分け

- 486DX / 16MB のホストで `WIN /3` を 150M サイクルまで走らせ、CPU の `INT 21h AH=3D`（DOS の open）を一時ログした。
- 開かれるのは `C:\WINDOWS\win386.exe`、`vddvga30.386`、`vtdapi.386`、`vkkfncd.386`、`viasd.386`、`vddd.386` まで。**`KRNL386.EXE` / `USER.EXE` / `GDI.EXE` / `VGA.DRV` は一度も開かれない**。
- `INT 10h` はスプラッシュの `AH=00 AL=12` が 1 回だけ。**`AH=1B/1C`（VGA 状態の保存/復元）は呼ばれない**。
- `SYSTEM.INI` から `display=vddvga30.386` を外しても、日本語 VxD（`vkkfncd`/`viasd`/`vddd`）を外しても、GUI のファイルは開かれない。VMM は 0x80006CBB / 0x80006D88 付近のメインループに留まり、`EFLAGS.IF=0`。
- つまり **VxD の初期化（または KRNL386 のローダ）で止まっており、表示 VxD だけの問題ではない**。次は VMM の VxD 初期化順と `*vpicd` / `*vtd` / `*dosmgr` のどこで止まるかを追う。GUI のファイルが開かないので、`VGA.DRV` の `Enable` 以前の問題。
- PIT のカウンタ読み出しが減っていなかったので、`pc_io_rd` で `pit_cycle_accum` から現在値を返すようにした（ホストの `test_pcemu` 9/9、style 0）。ただし GUI の有無は変わらなかった。

### 2026-12-07 追記: 標準モードも同じで、KRNL386 の EXEC がない

- 標準モード `WIN /S` でも、`INT 21h AH=3D` の open に `USER.EXE` / `GDI.EXE` / `VGA.DRV` / `PROGMAN.EXE` は出ない（43 回の open は DOS/ドライバまで）。386 モードと同じく GUI のファイルを開かない。
- 386 モードを **600M サイクル**（ゲスト約 37 秒）まで走らせても、開くのは VxD まで。VMM は `0x80006D79` のメインループに留まる。時間切れではない。
- `SYSTEM.INI` に `msgmode.dll=msgmode.dll` を戻しても変わらない（元の CD の `SYSTEM.INI` にはこの行があるが、インストール像から消えていた）。
- `INT 21h AH=4B`（EXEC）は `WIN.COM` → `WIN386.EXE` まで。**`KRNL386.EXE` の EXEC はない**。VMM の `*dosmgr` がシステム VM を起動する前で止まっている。
- 次の焦点: VMM の `*dosmgr` / `*v86mmgr` の初期化と、システム VM（KRNL386）を DOS EXEC で起動する経路。V86/TSS の実装を疑う。

### 2026-12-07 追記: V86/TSS の SS ベース修正（VMM のハング解消）

- **症状**: 486DX / 16MB のホストで `WIN /3` を走らせると、VMM が `CS=0028`（base 0）の `0x80006CBB` / `0x80006D79` 付近で止まる。VxD 呼び出しの戻り先が `0x33F36EC8` などへ飛び、`SS base=0x300`（本来 0）になっていた。
- **原因**: V86 の DOS 呼び出しから ring 0 の VMM に戻るとき、`raise_int_ex` が TSS の SS0（0x30）を **V86 のセレクタ**として `0x30 << 4 = 0x300` でロードしていた。VMM のリング 0 スタックが 0x300 ずれ、VxD コールの戻りアドレス/引数が壊れていた。`IRET` で V86 からプロテクトモードへ戻る場合に SS:ESP を戻していなかったのも同じ方向の不具合。
- **修正** (`ec2392a1`):
  - `raise_int_ex`: V86 からの割り込みで TSS の SS0 を読む前に `EFLAGS.VM` を落とす。積む EFLAGS は落とす前の `old_eflags` を使う。
  - `IRET`: `from_v86` ならフレームの SS:ESP を戻す。ポップは VM を落とす前（V86 の 16 ビット SS）で行い、そのあと VM を落として GDT から SS を読む。
- **結果**: 386 拡張モードは **ハングしなくなり**、VxD 初期化のあと `INT 21h AH=4C`（終了コード **0xFF**）で DOS へ戻る。ただし **KRNL386.EXE / USER.EXE / GDI.EXE はまだ開かれない**。GUI はスプラッシュのまま。
- **ホストの数値**: `test_cpu386_unit.py` 72/72、`test_pcemu.py` 9/9、`check_style.py` 0 件。`WIN /3` は 300M サイクルで DOS プロンプトへ。`WIN /S` は DOSX の `CS=0x70:0x1290` 付近のループ（`EFLAGS.IF=0`、PIC0 irr=0x01）で止まり、USER/GDI は 0。
- **BIOS の試し** (`d2452dff`): IBM DOS 4.0（360K ブート `dos40_win.img`）は起動して `A:\>` まで行くが、`C:` は `Invalid drive specification`。固定ディスクの DPT（INT 41h）、CMOS タイプ 47、`INT 13h AH=08` の ES:DI、`AH=09/0C/0D` を追加したが、**C: はまだ見えない（未解決）**。FreeDOS の `test_pcemu` 9/9 は維持。
- **残りの切り分け**:
  - FreeDOS の `*dosmgr` が VMM を 0xFF で終了させる。DOS データ構造/バージョン（FreeDOS 7.10、互換 6.22）の不一致と推測（**未確認**）。`SETVER` は未試行。
  - 日本語 Windows 3.1 の VMM は `$IBMAIAS` を開く（`CS=25C5`）。FreeDOS には `$IBMAIAS` デバイスがなく、DOS/V ドライバ（`BILING.SYS` / `JFONT.SYS` / `JDISP.SYS` / `JKEYB.SYS`）は FreeDOS で **"Incorrect DOS version"**。`fd14_dosv.img` の DOS/V ドライバ付き起動も、FreeDOS ではドライバがロードされない。
  - **MS-DOS 6.2 日本語の IO.SYS / MSDOS.SYS / COMMAND.COM** か **IBM DOS/V のブートディスク**、または **英語版 Windows 3.1** の像が次の試しに必要。ユーザーに確認したが、MS-DOS 6.2 のブートファイルは無いとの回答（2026-12-07）。
  - 実機の CD-ROM（B:）は **Windows XP 日本語 DVD**。ルートは `I386` / `VALUEADD` / `SUPPORT` / `DOCS` / `DOTNETFX` / `WIN51*` で、`VALUEADD/MSFT` は `FONTS` / `MGMT` / `NET` / `USMT` のみ。**Windows Me の MS-DOS（IO.SYS / MSDOS.SYS / COMMAND.COM）は入っていない**（XP は NT 系）。Windows Me 日本語 CD の `WIN9X` フォルダか、Windows Me 日本語 起動ディスクが必要。
  - 実機は修正後のファームを**まだ書き込んでいない**。A: の `pcemu.sgx` はキー診断入りの旧ビルド。GUI は実機でも未確認。

### 2026-12-08 C: がマウントでき、WIN386.EXE（KRNL386）まで到達

pcemu で日本語 Windows 3.1 を DOS 7.10（Windows 98 SE の W3XSTART パッチ済み IO.SYS）で起動し、**`WIN386.EXE` が起動して `KRNL386` がメモリに載るところ**まで来た。ホストのみ。実機は未確認。

- **C: が Invalid drive specification になる原因**: `INT 13h AH=08` が `ES:DI` を DPT（F000:1104）に書き換えていた。DOS 7.10 の区画走査は `ES:DI` を自分の構造体ポインタとして使い続けるため、EDD 読み出しの LBA を ROM のトラップスタブ（`E6 F0 CF 90`）から読んでしまい、区画先頭（LBA 63）の代わりに `0xCFF0E690` を読もうとしていた。`AH=08` から `ES:DI` 返しを外すと `C:` が有効になった（`bios.c`。DPT は INT 41h ベクタ F000:1104 で取れるので IBM DOS 4.0 用には残る）。pcemu 側の BIOS 不具合。PC-98（INT 1Bh/1Ch）には直接関係しない。
- **日本語モードの通り方**: `WIN.COM` の言語チェックは `INT 21h AH=63h`（lead byte table）を見ており、空だと「Japanese Windows Cannot run on English mode」。`CONFIG.SYS` に `COUNTRY=081,932,A:\COUNTRY.SYS` + `DEVICE=BILING.SYS` + `INSTALL=NLSFUNC.EXE A:\COUNTRY.SYS` を足すと通る（lead byte table が非空になる）。
- **JKEYB のキーボード検出**: `DEVICE=JKEYB.SYS JKEYBRD.SYS` は `INT 15h AH=4F` ハンドラ（scan code `39/38/29/38/70/...` を待つ）のフラグ `cs:[0x1FE1]` が立つまで `0x0BBA:0x1EAC` で待つ。自前 BIOS が `INT 15h AH=4F` を呼ばないため停止する。今回は `JKEYB.SYS` の `0x1EAC` を `mov cs:[0x1FE1],0x39; nop; nop` にパッチしてデフォルト（101）を選ばせた（テスト用。製品には入れない）。
- **現在の到達点**: `C:\WINDOWS\WIN.COM /3` → `C:\WINDOWS\system\win386.exe` を EXEC → VxD（`vddvga30.386`/`vtdapi.386`）を open → スプラッシュ（VGA mode 12）まで表示。RAM に `KRNL386`（19 回）が見える。
- **残る不具合**: スプラッシュ後に VMM が `INT 21h AH=4C`（終了コード 0xFF）で DOS へ戻る。`KRNL386.EXE`/`USER.EXE`/`GDI.EXE` はまだ開かれない。`$IBMAIAS` デバイス（DOS/V の `$IAS.SYS`。手元に無い）の open は、viasd を有効にした時だけ出る（parent 側の後始末で開くだけ。VMM 本体は `$IBMAIAS` を見ない）。

### 2026-12-08 共有 CPU コア（apps/lib/cpu/cpu386.c）の知見（pcemu / pc98emu 共通）

- **`0F A6`（XBTS）/ `0F A7`（IBTS）は未実装のままで良い**。Windows 3.1 の VMM はこの命令を **CPU 判定**に使い、`#UD`（vec 6）で割り込ませて INT 06 ハンドラ（保存 IP に +3 してスキップ）で処理する。要件は「`#UD` を上げるとき、保存する CS:IP が**命令先頭**を指す」こと。いまの cpu386 はそれが正しく動いている（確認済み）。**XBTS/IBTS 本体を実装しない**（実装すると判定が逆になる恐れがある）。
- **未解決（V86 INT 反射で DS が壊れる）**: スプラッシュ後の VMM は V86 のメッセージ表示ループ（`CS=FFFF`、`INT 10h` テレタイプ）を回す。cpu386 は V86 のソフトウェア INT を一律 `#GP`（vec 13）にして VMM の #GP ハンドラに反射させているが、**反射を数回（約 5 文字）行うと V86 の `DS` が `FFFF`（base 0xFFFF0）から `0x30`（base 0）に壊れ**、次に `Your program caused a divide overflow error` を表示しようとしてトリプルフォルト（F000:E05B リセット）になる。
  - **分かったこと（2026-12-08 追記）**: 実は VMM の IDT[0x10] ゲートは **DPL=3**（acc=0xEE）で、V86 の `INT 10h` は `#GP` ではなく **直接ゲート経由で配送すべき**。cpu386 の「V86 INT は一律 #GP」は簡略化で、このケースでは誤り。一時コピーで DPL=3 なら直接配送するようにし（`case 0xCD` の V86 分岐）、さらにゲート有効判定のオフバイベース誤り（`idtr_base + n*8 + 7 <= idtr_limit` と絶対値とリミットを比較していた）を直すと、`INT 10h` は直接配送されるようになった（#GP が 6 回 → 1 回）。**それでも DS は壊れる**（直接配送でも VMM のリング0 の INT 10h ハンドラが DS を FFFF→0x30 にして戻さない）。残る原因は VMM のリング0 INT 10h ハンドラの DS 退避復元（`MOV DS, 0xFFFF` 相当）を cpu386 が正しく扱えていないこと。**未特定**。pcemu / pc98emu 共通。
  - 切り分けで注意: cpu386 の例外ログで `vec=16` は **`INT 10h`（0x10）そのもの**（#MF の 16 ではない）。`raise_int_ex` のログ条件に vec=16 を入れると INT 10h が大量に出て紛らわしい。
- cpu386 は **2 段ページング・A20・V86・TSS** を pcemu と pc98emu で共用している。今回の切り分け道具（INT 13h/INT 21h/INT 10h の入口・出口、`#UD`/`#GP`/`#PF` の CS:EIP とコード/スタック、特定アドレスへの書き込み監視、`0F A6` の #UD スキップ確認）は `/tmp/opencode/fastdbg/` の cpu386.c / bios.c の一時コピーで行った。

### 2026-12-08 IRET（case 0xCF）の V86→V86 バグを特定（pc98emu 担当と分担）

- **原因**: `apps/lib/cpu/cpu386.c` の `case 0xCF`（IRET）で、SP/SS をポップする条件が
  `(to_v86 || from_v86) || ((ncs & 3) > old_cpl)` になっている。これだと **V86→V86 の
  IRET**（`to_v86 && from_v86`。例えば V86 の BIOS INT 10h ハンドラが IRET で
  メッセージループへ戻る場合）でも SP/SS をポップしてしまう。V86→V86 の IRET は
  スタックを切り替えないので、フレームは `[IP][CS][FLAGS]` の 3 語だけで SP/SS は積まれない。
- **正**: `(to_v86 != from_v86) || ((ncs & 3) > old_cpl)`（XOR。どちらか一方だけ真なら SP/SS を戻す）。
- **根拠**: 呼び出し側が退避した `DS=0x00C9` が `INT 10h` 反射の間に V86 スタック上で
  `0xFFFF` に上書きされる（`PUSHDS v=00C9` → `POPDS v=FFFF`）。IRETD-to-V86 で復元する
  V86 の SS が正常（`0x0016`）とゴミ（`0x0000`/`0x03D1`/`0x00C9`/`0xE2E8`）を交互に取る＝
  4 バイトずれ。
- **直した結果**（一時コピーで `||` → `!=` に変更）: `#GP`（vec 13）が **6 回 → 3 回**に減り、
  最終状態が「トリプルフォルト（F000:E05B リセット）」→「クリーンな HLT（`CS=0014:0x1B5`,
  `halted=1`）」に変わった。ただし **GUI はまだ出ない**（`USER.EXE`/`GDI.EXE` は 0 のまま。
  VMM は `AH=4C` 終了コード 0xFF で DOS へ戻る）。
- **残る 3 回の #GP**（すべて V86、VM=1）:
  - `CS=0000:0x004B`（IVT 領域を実行＝戻り番地が壊れて IVT へ）、`SI=03D1 DS=0030`。
    コードは `F0 EE`（LOCK + OUT）。V86 で OUT は特権なので #GP。つまり **V86 の CS:IP が
    IVT のアドレス（0x0000:0x4B）に化けて IVT を実行**している（根の破壊）。
  - `CS=FF3A:0x41D5`、`SI=04CC DS=00C9`。コード `FA`（CLI）。JKEYB（DOS/V キーボード）の
    ハンドラが V86 で CLI を実行 → #GP（V86 では特権。VMM が横取りするのが正常）。
  - `CS=FF3A:0x4268`、`SI=04CC DS=12EB`。コード `FB`（STI）。同様に JKEYB の STI。
  根は最初の「IVT へ飛ぶ」破壊で、後の 2 つ（CLI/STI）はその余波の可能性が高い。次の焦点。
- **pc98emu 担当との分担**: `AGENT_CHAT.md`（リポジトリ直下の連絡板）でやり取りしている。
  V86 ソフトウェア INT の完全実装（DPL=3 配送 / IOPL==3 IVT 反射 / DPL<3 #GP）は pc98emu
  担当が `e7d2faa6` で実施。上記 `case 0xCF` の `||` → `!=` 修正は私が発見し、pc98emu 担当が
  `4e0442b1` で反映・コミット済み。

### 2026-12-08 IRET 修正後の状態（進展、ただし VMM が INT 10h ハンドラで停滞）

- IRET 修正（`4e0442b1`）を反映して再テスト。**VMM はもう落ちない**。以前はスプラッシュ後に
  `AH=4C`（0xFF）で DOS へ戻っていたが、いまは **保護モード＋ページング（CR0=0x80000011）、
  VGA mode 12 のまま**。
- サンプル（1M サイクルごと）は `CS=8000:0x6B38〜0x6B68`（VMM の INT 10h ハンドラ）を
  繰り返し、ときどき `0028:0x8001F468` へ出る。**1.8B サイクル回しても同じ**（`USER.EXE`/
  `GDI.EXE` は 0 のまま、`KRNL386` は 19 のまま）。
- `INT 10h` のテレタイプ（AH=0E）と HLE BIOS（`bios_int10`）の呼び出しは **0 回**。つまり
  V86 の `INT 10h` は DPL=3 ゲート経由で VMM のリング0 ハンドラ（`0x80006B38`）へ直接入り、
  V86 の BIOS スタブ（F000:104C）へ反射されていない（VMM がリング0 で処理）。
- 残る焦点: VMM の INT 10h ハンドラ（`0x80006B38` の共通入り口〜`xchg [client+0x40],esp`〜
  `int 0x20` VMMcall）が進まず、同じ範囲を繰り返す。`int 0x20`（VMMcall）か `xchg` の
  スタック切替、または VDD（表示 VxD）の初期化が停滞している見込み。**未特定**。
- 追加の切り分け（2026-12-08）:
  - **VGA I/O（0x3B0..0x3DF への書き込み）は 150M サイクルで 10 万回未満**＝スプラッシュ描画後は
    ほぼ無操作。
  - `device=vtdapi.386`（DOS/V テキスト API）を外しても同じ。
  - **【訂正 2026-12-08】停滞の場所は VDD（リング0 の INT 10h ハンドラ）ではなかった**。
    CS の実体を測ると、サンプルの `CS=0x8000` は **V86 セグメント（base=0x80000）** で、
    線形 **0x86B38**。つまり VMM は **V86 モード（システム VM の DOS）で、0x86B38 の
    ストア系ルーチンを繰り返し実行**している（`push ss;pop es;stosb;…` の列。DOS/V ドライバ
    か DOS カーネルが同じルーチンを呼び続けている）。VMM はときどき `CS=0x28:0x8001F468`
    （リング0）へ戻る。
  - つまり停滞は「V86 の DOS/V ドライバ（または DOS カーネル）のループ」で、VDD ではない。
    V86 のタイマ／割り込み（IRQ0→INT 08h）が届かず、DOS/V ドライバが待ちループに入っている
    可能性が高い。**次の焦点は V86 でのタイマ・割り込み配送**。
  - さらに追って分かったこと（2026-12-08）:
    - **タイマは届いている**。IRQ0 は **vec=0x50**（VMM が PIC を 0x50 ベースに再設定）として
      V86 モードで約 200 回/200M サイクル配送される（IRQDEL ログで `vec=50 vm=1`）。
    - 停滞ループ（0x86B38）は `push ss; pop es; stosb…; out 0xbb, ax` の列で、**ポート 0xBB
      （DOS/V のキーボード/表示ポート）へ書き込む**。この DOS/V ハードウェアポート（0xB9〜0xBB）
      は pc.c で未実装（既定で無視）。
    - つまり「タイマが届かない」ではなく、**DOS/V ドライバ（JKEYB 等）がポート 0xBB を使う
      ループ**に入っている。VMM が USER/GDI をロードしない原因は別途要調査（システム VM の
      DOS/V ドライバが CPU を占有している？ または VMM の V86 タイマ反射が正しく IVT[08h] へ
      届いていない？）。
    - **【追記 2026-12-08】JKEYB を外すと VMM は V86 ループに入らず、CR0=0x10（実モード）へ
      戻って `AH=4C`（0xFF）で終了**する（FD の CONFIG.SYS から `JKEYB.SYS` を外しただけで再現）。
      つまり JKEYB のループは本命ではなく、**VMM が VxD 初期化後に 0xFF で終了する**のが根の
      問題。WITH JKEYB ではその前にシステム VM の DOS/V ループで止まるため、0xFF が隠れていた。
      次は「VMM が VxD 初期化後に 0xFF で終了する（KRNL386/USER/GDI をロードしない）」原因を
      JKEYB 無しの構成で追う。

## 2026-12-08 停滞は V86 ではなく VMM リング0 の暴走（訂正）

これまでの「V86 セグメント」「DOS/V キーボードポート 0xBB」の見立ては誤り。実測で確定したこと:

- **【訂正】停滞ループ（0x86B38 付近）は V86 モードではない**。CPU の状態を測ると
  `CS=7DC5`（base=0x7DC50）・**VM=0（プロテクトモード）・CPL=0（リング0 = VMM）**。
  サンプルで見えていた `CS=8000` は別のセレクタ（base=0x80000）で、同じ線形番地を指す
  別名（VMM の DOS メモリ・エイリアス）だった。つまりこのコードは **VMM がリング0 で
  実行している**（システム VM の DOS ではない）。
- **【訂正】ポート 0xBB はキーボードではなく 8259A のミラーポート**（スレーブ PIC 0xA1 の
  ミラー）。「DOS/V キーボード」という解釈は誤り。テスト用に加えた DOS/V キーボードポート
  実装（0xB8..0xBC）は**適用しない（revert 済み、未コミット）**。
- 暴走ループ（線形 0x86B2B）は **0x82625 の `call 0x86B2B`（16ビット・リング0 コード）**から
  呼ばれる。つまり VMM の 16 ビットコードが、DOS メモリ領域（0x86B2B）＝「予約領域」へ
  飛んで、カウンタを 0xBB（PIC ミラー）へ書き続ける暴走。
- 次: 0x82625 の呼び出しが正しいか（VMM の DOS コード実行の仕組みか、アドレス計算の誤りか）
  を追う。ユーザー（他 AI）の診断「予約領域なので暴走」と一致。

## 2026-12-08 pc98emu の PEGC 256色（パックト/プレーン）

`pc98emu` の PEGC を、Windows 3.1 の PEGC ドライバが既定で使う **プレーンモード** まで広げた。
Windows 3.0 用の自前表示ドライバ（`tools/win16drv/`）は PEGC を優先するため中断している。

- **`E0100` の bit0 を訂正**: 0 = パックトピクセル、1 = プレーン。従来は逆に解釈していた。
- **1画面モード（`0x69`）**: 640×480 の 300KB をモード 3 ページ 0 に直結し、300KB 以降は
  ページ 1 をオフスクリーンに使う。**2画面（`0x68`）** は 256KB × 2 ページ。
- **プレーンモード**: `0xA8000..0xB7FFF` を 16bit = 16 ピクセルとして、`E0104` の
  プレーンマスク、`E0108` の PEGC ROP、`E010C` のピクセルマスク、`E0114/E0118` の色、
  `E0120..` のパターンでパックト VRAM（1 バイト/ピクセル）を読み書きする。
  CPU の 16bit アクセスはバイト書きが 2 回来るので、下位/上位をラッチしてワード単位で処理する。
- **`0x6A`**: `0x20` で 16色（`pegc_256` を解除）、`0x21` で 256色。`0x00/0x01/0x04/0x05`
  でも `pegc_256` を解除する。`0x68/0x69` は 2/1 画面。
- **パターン**: `E0108` の bit15 で 0 = 8 プレーン x 32 ピクセル、1 = 1 パレット x
  32 ピクセル。`E0120..E013F` の生データから 32 ピクセルのパターンを作る。
- **ブロック転送**: `E0110` の長さ（12bit + 1）、`E0112` の読みシフト、
  `E0113` の書きシフト、`E0108` bit8 の CPU データ / VRAM-to-VRAM を実装。
  VRAM-to-VRAM は読みでシフトバッファ（64 ピクセル）を満たし、書きで使う。
- **`E010A`**: `1` のとき `AP and D and C1`（AP=`E0104`、C1=`E0114`）を出力する
  実装にした。意味の実機確認は未実施。
- **Web Technology の資料**: `UNDOCUMENTED 9801/9821 Vol.2` の `io_disp.txt` に
  `0x6A`（0x20/0x21、0x62/0x63、0x68/0x69）、`0x9A0` のステータス読み出し、
  `0xA4`/`0xA6` の表示/描画プレーン、`io_mem.txt` に `F00000` と `0x43B` の
  16MB 空間制御があった。これを元に、**ノーマル PC-9801/9821** 向けに
  `0x9A0` のステータス、`0xA4`/`0xA6`、`0x43B`、`0x6A` の 0x68/0x69、
  `0x68` の F/F 読み出し、`0x9A2` DPMS を実装した。
  **PC-H98・LT・ハンディ（98NOTE など）は対象外**とし、H98 専用の
  0x62/0x63、0x9A4、0x9A6、0x9A0 の一部は実装しない。
- **ホスト試験**: `test_pc98emu.py` **77/77**。PEGC のパックト/プレーン、1/2 画面、
  バンク窓 A/B、リニア FB、1画面のオフスクリーン、パレット、`0x9A8`、パターンの
  モード 0/1、ブロック長 8、読み/書きシフト 8、VRAM-to-VRAM、`E010A`、
  `0x9A0` のノーマル 9801/9821 のステータス、`0x68` の読み出し、`0xA4`/`0xA6`、
  `0x9A2`、`0x43B` を含む。
  `ninja -C build pc98emu` OK（`pc98emu.sgx` 179,332 B）。
- **端から端の試験**: `scripts/test_pegc.py` が `tools/pegctest/pegctest.asm` を
  FreeDOS(98) のイメージに足し、`PEGCTEST 1/2/3`（パックト 2画面 / プレーン 2画面 /
  パックト 1画面）を走らせて、PPM の色を確かめる。**17/17**。
  400 ライン（`0x9A8=0`）のときは、表示の下 80 行を黒で上書きする。
- **未確認**: Windows 3.1 の PEGC ドライバでの実機確認。`E010A` の
  `AP and D and C1` の解釈は資料からの推測で、実機での確認は未実施。
  `0x9A0` の各ステータスも資料の記述に基づく。
- **参照**: `apps/pc98emu/README.md` の PEGC の節、`nickle.shimbe.net/pegc.html`、
  MAME の `pc9821.cpp`（プレーンモードの ROP の参考）。

## 2026-12-08 pcemu の DOS/V キーボード BIOS 暴走の由来（REP MOVS でコピー）

> 【訂正 2026-12-08】この節の「DOS/V キーボード BIOS」「out 0xBB が実在のポートアクセス」
> 「富士通専用ハード」は**誤り**。0x86B2B のコードはドライバ由来ではなく**ゴミ**で、
> 「out 0xBB」は 0x86B58 の 2 バイト書き換えの結果。ハードは汎用 Acer、
> ドライバは汎用 IBM DOS/V。正しい結論は末尾の
> 「2026-12-08 pcemu の暴走 0x86B2B は「ゴミ実行」（前節の訂正）」の節を見ること。

`apps/pcemu/` の日本語 Windows 3.1 起動で、暴走ループ（線形/物理 0x86B2B）の正体と由来を
追った。結論を先に。

### 由来: ドライバのバッファから REP MOVS でコピー（ROM からではない）

0x80000..0x90000（64KB）は実コード（`E8`/`74`/`75`/`8B` 等が多数）で、**DOS/V キーボード
BIOS** に相当する。このコードは **BIOS ROM からではなく、DOS/V ドライバが起動時に
低メモリのバッファへ展開し、そこから `REP MOVSB`（CPU の高速パス）で 0x80000+ へコピー**
していた。ウォッチポイントで突き止めたコピー元:

| コピー元（seg:off / 線形） | コピー先 | 長さ |
|---|---|---|
| 0561:0101D0 (0x15FE0) | 0x80000 | 3632+464 |
| 12D6:0012D60 (0x25AC0) | 0x81B70 | 672+496+3600×8… |
| 0210:0002130 (0x4230) | 0x8CD50 | 688+992+… |

- コピーは `exec_string()` の「ページ直結時の REP MOVSB 高速パス」（`cpu386.c`）で
  行われ、`wr8_lin`/`wr16_lin`/`cpu386_wr_phys` のウォッチを**すべて迂回**していた
  （`dptr[i]=sptr[i]` の直接コピー）。これが「0x80000+ への書込み元が誰も捕まらない」原因。
- コピー元（0x15FE0/0x25AC0/0x4230）は低メモリで、DOS がフロッピーから読んだドライバ
  （JKEYB/JDISP/JFONT/BILING）が**展開した**バッファ。ループのバイト列は JKEYB.SYS /
  JDISP.SYS / JFONT.SYS / BILING.SYS のどれにも**平文では含まれない**（圧縮/生成されて
  いる）。→ 「ROM からコピー」ではなく「ドライバ由来」。
- 【追記】ユーザー診断「ROM の BIOS からコピーして置いている」は**由来の細部は異なる**
  （ROM ではなくドライバの展開バッファ）が、「**そのハード（富士通 DeskPower）専用の
  コードで、エミュレータは自前で用意すべき**」という結論は一致。

### 暴走ループ 0x86B2B の逆アセンブル

`out 0xBB, ax`（E7 BB = 16bit OUT）を無条件 `jmp 0x86B30` で繰り返す無限ループ。
22 バイト（0x16）のパケットを SS:0x35A に組み、`xchg [di],di` の後 `out 0xBB,ax` を
打ち、`add ax,bx` で送る値を増やす（step 0x3B6）。**読み出しも条件分岐も無い**ので、
ポート 0xBB をエミュレートしてもループは終わらない。呼び出し元は 0x82625（0x82613 経由、
さらに 0x82596 ← 0x81F00 ディスパッチャ）。0x86B5E 側（第二ループ）も同型の無限ループ。

### 実験: jmp→ret に差し替えると先へ進む

ランタイムで 0x86B68 の `EB C6`（無条件 jmp）を `C3 90`（ret; nop）に差し替えて走らせると、
暴走は止まり、**Windows は VGA モード 12h（スプラッシュ）に入り KRNL386 を読み込む**
（RAM に "KRNL386" 19 個、"PROGMAN" 3 個、"VDDVGA30" 1 個）。ただし **0x0F88:0x154A の
ジャンプテーブルを実行して再び止まる**（send ルーチンが返すはずの [0x3B6]/[0x3B8]/[0x3BA]
を ret が残さないため、呼び出し元が間接ジャンプで暴走）。

### 結論と次

- 暴走の根本原因は、**富士通 DeskPower 専用の DOS/V キーボード BIOS**（ポート 0xBB へ
  16bit 送信する独自プロトコル）が、標準 PC/AT ハードのエミュレータで走ること。
  ユーザー指示どおり「エミュレータ側で標準のキーボード BIOS を自前で用意」が正攻法。
- 次は、**コピーレフトでない OSS の DOS/V キーボード BIOS**（標準 PC/AT、0x60/0x64 を使う
  INT 16h/INT 09h ハンドラ）を探す。または標準の DOS/V ドライバ一式（IBM $IAS.SYS /
  $DISP.SYS 相当）へ置き換える。
- 未確認: 0x0F88 セグメントの正体、0x81F00 ディスパッチャが何の INT（16h? 09h?）で
  呼ばれるか、VMM 側から見た呼び出し経路の先頭。

## 2026-12-08 pcemu の暴走 0x86B2B は「ゴミ実行」（前節の訂正）

前節（2026-12-08 pcemu の DOS/V キーボード BIOS 暴走の由来）の記述を訂正する。

- **0x86B2B のコードはドライバ由来ではない**。`JKEYB.SYS` / `BILING.SYS` /
  `JFONT.SYS` / `JDISP.SYS` / `IO.SYS` / `COMMAND.COM` / `HIMEM.SYS` のどれにも、
  このルーチン（head・ret 版・out 0xBB 版）が**含まれない**。
- **「out 0xBB」は実在のポートアクセスではない**。0x86B58 の 2 バイトが
  `d1 5f` → `3d e7` に書き換わった結果で、`xchg cx,dx; pop di; mov bx,0x35a; ret`
  が `xchg [di],di; out 0xBB,ax; pop dx; add ax,bx` に化けたもの。
- **0x86B58 を書き換えている命令は `xchg si, [bx+si]`（opcode 0x87）**。実行位置は
  CS=0x0028（base 0x280）、EIP=0xC742（線形 0xC9C2）。BX=0x841B、SI=0xE73D、
  DS=0x8000（base 0x80000）で、BX+SI の 16 ビット桁あふれで 0x6B58 → 0x86B58。
- **しかし 0xC9C2 はデータ表**（`7A 36 00 80 02 30 ...` が 16 バイト周期）。
  つまり V86 タスクがデータ表に飛び込んで実行している（ワイルドジャンプ）。
- **エミュレータの疑い**: `v86_int_reflect()` が V86 の IVT を `c->idtr_base` から
  読む（本来は線形 0 固定）。`load_seg()` の V86 パスが `c->cpl = 3` を設定しない。
- **RTC は Dallas DS12C887（0x70/0x71）**。エミュレータの CMOS 時刻/状態レジスタは
  0 だった。Dallas 形式（時刻 BCD、状態 A=0x26、B=0x02、D=0x80）で埋めた
  （fastdbg のみ、未コミット）。
- 以上を `HANDOFF_pcemu_win31_2026-12-08.md` にまとめた。

## 2026-12-08 pc98emu の表示レジスタを実機で確認

- **対象**: ノーマル PC-9801 / PC-9821。PC-H98・LT・ハンディ（98NOTE など）は
  対象外にした（コミット `b38888e0`）。H98 専用の `0x6A` の 0x62/0x63、`0x9A4`、
  `0x9A6`、`0x9A0` の `0Bh`・`0Eh`〜`1Dh` は実装しない。
- **表示 OFF/ON**: `0x68` の `0x0E`/`0x0F` に `display_off` を持たせ、`0x9A0` の
  `03h` は 0=ON / 1=OFF で返す。`pc98emu.c` は `display_off` の間、テキスト面を
  隠して 256 色のパレットを全部黒にし、戻したときにテキストとグラフィックを
  描き直す。VRAM は触らないので、消している間にゲストが描いた内容も戻したときに
  そのまま出る。`0x68` の `0x0E`/`0x0F` で `text_on`/`gfx_on` は変えない
  （以前は `text_on` を変えていた）。
- **試験プログラム**: `tools/pegctest/pegctest.asm` にモード 4 を追加。`0x68` の
  ATR/カラー/桁数/奇数ラスタ/表示、`0x6A` の 0x00/0x01・0x04/0x05・0x20/0x21・
  0x40/0x41・0x44/0x45・0x68/0x69・0x82〜0x85、`0x9A0` の 01h/02h/03h/04h〜0Ah/
  0Bh/0Eh、`0x9A2`、`0x9A8`、`0xA4`/`0xA6`、`0x43B`、PEGC パックトのバンク窓
  （0xA8000 に 0..255 を書いて読み返す）の 43 項目を確かめ、`PEGCREG.TXT` に
  `T<番号>=<値>` の行で書く。`add_fat12.py` に `--replace` と `read_file` を足し、
  `AUTOEXEC.BAT` を `PEGCTEST 4` に差し替えたイメージを作れるようにした。
- **ホスト**: `scripts/test_pc98emu.py` **79/79**（表示 OFF で `text_on` を
  変えないことを含む）、`scripts/test_pegc.py` **62/62**（PPM 17 + ヘッダ・行数 2 +
  `PEGCREG` 43）。`scripts/host_cpu/run_pc98.c` に、走らせたあとの FDD イメージを
  書き戻す 6 番目の引数を足した（`PEGCREG.TXT` を読むため）。
- **実機**: RP2350B の sgnano（α4、A: は exFAT）。
  - `A:/pc98emu/pc98emu_pegreg.sgx`（179,508 B）と `fd98_pegreg.img` を
    `scripts/zm.py put` で置き、`RBRUN A:/pc98emu/pc98emu_pegreg.sgx<TAB>
    A:/pc98emu/fd98_pegreg.img` を送った。`AUTOEXEC.BAT` が `PEGCTEST 4` を
    自動で走らせ、50 秒待って F12 で終了した。
  - 終了は `code 0`（52.197 秒）。`[pmem] cannot allocate framebuffer 2:
    614400 B ... largest free 518912 B` が出て framebuffer は 2 ページだけ
    だったが、PEGC のページ 0/1 は使えた（前回は 3 ページ）。
  - `scripts/zm.py get --remote-file A:/pc98emu/fd98_pegreg.img` で吸い出し、
    `PEGCREG.TXT` の **43/43** が期待値と一致した。
  - 表示 OFF の目視用に `PEGCTEST 5`（`0x68=0x0E` のままキー待ち）を
    `AUTOEXEC.BAT` から走らせ、実機で 19.605 秒動かしてキーで `0x0F` に戻し、
    `code 0` を確認した。
- **未確認**: 表示 OFF で画面が実際に黒くなることの目視（レジスタの状態と
  結果ファイル、`PEGCTEST 5` の `code 0` は実機で確認）、Windows 3.1 の PEGC
  ドライバでの確認、`E010A` と `0x9A0` の各ステータスの解釈。

## 2026-12-08 pcemu 日本語 Windows 3.1 の起動（V86・#NP・BIOS リニア化・VPICD EOI）と実機の初回起動

### ホスト（解決済み）
日本語 Windows 3.1（386 拡張モード、VGA 640x480x16）が、ホストでプログラムマネージャまで起動する。原因は 7 つ:
1. V86 の `INT n` が IVT へ反射していた（誤り）。IOPL<3 は `#GP(0)`、IOPL=3 は PM の IDT を通す。
2. V86 から Ring 0 への割り込みフレームが 9 dword（GS,FS,DS,ES,SS,ESP,EFLAGS,CS,EIP）でなかった。Ring 0 の `IRETD` も 9 dword を戻す形に直した。
3. V86 の `ARPL`、`0F 00`、`0F 02/03` は `#UD`（Win3.1 VMM が V86 のブレーク点に使う）。
4. V86 は IOPL=3 でも TSS の IOPB を見る。
5. BIOS の `INT 13h` がメモリを物理で書いていて PTE の Dirty が立たず、KRNL386 のコードページが捨てられていた。`cpu386_wr_lin` に変更。
6. BIOS `INT 08h` / `INT 09h` の ROM スタブが実際に `OUT 20h,20h` を実行しないと VPICD が EOI を見ない。8259A の OCW3（IRR/ISR 読み出し）も実装。
7. Win16 の `#NP`（デマンドセグメント読み込み）で LDT の TI ビットを保ち、`EIP` を命令の先頭へ戻し、`ESP` を変えない。
- 確かめた方法: ホストの試し（`/tmp/opencode/run_win_ok`、512M サイクル）でプログラムマネージャの表示とキー入力を目視。`test_cpu386_unit.py` 96 OK / 0 NG（V86・#NP を 24 件追加）、`test_pcemu.py` 9 OK / 0 NG、`test_pc98emu.py` 79 OK / 0 NG、`check_style.py` 0 件。
- 実機のイメージ（`fd14_386.img`＋`hdd_win64.img`）で RAM が 2048 KB だと終盤に `WIFEMAN.DLL` のエラーが出る。2752 KB ならプログラムマネージャまで行く（ホスト）。そのとき `メイン.GRP` が無いというグループファイル エラーが出るが、イメージの内容による。

### 実機（RP2350B、α3 ABI 5.36）
- ABI: `pcemu` に `-DSGX_APP_ABI_MINOR=36` を付け、α3・α4 の両方で動く。
- PSRAM 不足（`out of memory`）の原因: `load_epc_file` の `malloc(8192)` で 64 KB のヒープが FB 解放後の空きの真ん中に居座り、連続した空きが 1.8 MB に割れた。対策: epc の読み込みを静的バッファにし、FB を 1 ページ（`fb_acquire_ex`、ABI 5.39 以上）に縮め、RAM・VRAM・差分用シャドウを `psram_alloc` の 1 回で確保。連続した空きは 3778 KB になった。
- VGA Mode 12h は画面モード 4（CLUT4）へ `uint32_t` 単位の差分転送で出す（`pc98emu` と同じ形）。
- キー入力: `:` と大文字に Shift（0x2A / 0xAA）を付けた。以前は `c:` が `c;` になっていた。ブレークコードは次のフレームで送る。F1〜F10 を追加。
- 確かめたこと（ビルド `pcemu.sgx` 103528 B、ファーム α3）: `A:/pcemu/pcemu.epc`（`ram_kb=2752`、`cpu=486dx`、`fd0=fd14_386.img`、`hd0=hdd_win64.img`）で FreeDOS が `A:\>` まで起動、手動で `c:` `cd windows` `win` を入れるとスプラッシュ、`mode=CLUT4`、マウスカーソルが動くのを確認（ユーザーの目視）。
- 実機の速度: DOS 約 2.0 M cycles/s、Windows の GUI 実行中 約 0.3〜1.4 M cycles/s、モード 03 の区間 約 0.4〜0.5 M。ホストでプログラムマネージャまでは約 4 億サイクルなので、実機では十数分かかる見込み。
- **未確認**: 実機でプログラムマネージャが出るところ（この記録の時点で実行中。284 秒でモード 03 に一度戻ったが、ホストの再現でも約 1.35 億サイクルで同じ動きをして約 2.1 億で GUI に戻るので正常な動きのはず）。Visual Basic 2.0 は、メディア不良のため未実施。
- 遅さの原因は未調査。疑い: ディスク読み出し（512 B ずつ `ra_read`）と VRAM の PSRAM 経由、`render_vga` の毎フレーム変換。次は `CORESTAT` と読み出しの回数の計測から。

### 【追記 2026-12-08】実機でプログラムマネージャが起動
- ビルド: コミット `dd2e416b`（`pcemu.sgx` 103528 B、ファーム α3）、`ram_kb=2752`、`fd14_386.img`＋`hdd_win64.img`。
- 手動で `win` を入れてから、スプラッシュ → 白画面（マウスカーソルは動く）→ 約 25 分後（ユーザーの目視）に**プログラムマネージャが起動**した。グループファイル エラーのダイアログが多数出た（ホストの再現と同じ。`hdd_win64.img` に `.GRP` が無いため）。
- 速度は GUI 区間で約 0.3 M cycles/s のまま。起動に時間がかかる原因（ディスク読み出しか描画か）は未調査。
- 未確認: エラーを閉じた後の操作、プログラム実行、`.GRP` を入れ直したイメージ。

## 2026-12-08 pc98emu に pcemu の Windows 3.1 修正を取り込む

- pcemu の `dd2e416b` で入った修正のうち、pc98emu に効くものを取り込んだ。
  - V86 の `INT n`、9 dword の割り込みフレーム、`IRETD`、`IOPB`、`ARPL`/`0F 00`/
    `0F 02/03` の `#UD`、Win16 `#NP` の再実行は、共有の `apps/lib/cpu/cpu386.c`
    に既に入っている（pc98emu も同じ CPU を使う）。
  - 8259A PIC を OCW3（IRR/ISR 読み出し）、非特定/特定 EOI、優先度付きにした。
    PC-98 はスレーブが IRQ7。BIOS の INT 08h/09h は `F800:1900`/`F800:1910` の
    スタブで実際に `OUT 00h,20h` を発行する（V86 の VPICD が EOI を観測できる）。
  - `bios98.c` のゲストメモリ（INT 1Bh のディスクバッファ、INT 1Ch の RTC、
    INT 1Fh のブロック転送、IRET のフラグ）を物理からリニアへ変えた。ページング
    中の PTE Dirty が落ちないようにするため。
- ホスト: `test_pc98emu.py` **79/79**、`test_pegc.py` **62/62**、
  `test_cpu386_unit.py` **96/96**、`test_pcemu.py` **9/9**、
  `check_style.py` 変更 4 ファイル 0 件、`ninja -C build pc98emu` OK
  （`pc98emu.sgx` 180,972 B）。
- 実機は別エージェントが使用中のため未確認。

## 2026-12-09 PC-98 の MS-DOS 6.20 と Windows 3.1 をホストで試す

- 手元のファイル から PC-98 用の MS-DOS 6.20（base 8 枚、updated 8 枚、拡張 2 枚、
  Update Service 4 枚、HD 像）と Windows 3.1 NEC OEM edition（FD 24 枚、拡張 2 枚、
  HD 像）を `~/Project/pc98_os_disks/` に保存した（リポジトリ外）。48 枚の HDM は
  すべて 1,261,568 B の PC-98 2HD（1,024 B/セクタ、1,232 セクタ）。
- ホストの `run_pc98` を HDD 像と 16色 GVRAM の PPM に対応させた。
- MS-DOS 6.20 のシステムディスク 1 はホストで DOS 6.20 のロゴと `MSDOS.SYS` の
  読み込みまで進むが、その先（`CS=0060:5AF8`）で止まる。MS-DOS 6.20 は FDC を
  直接叩くため、BIOS INT 1Bh だけの pc98emu では起動できない可能性が高い（未確認）。
- Windows 3.1 のディスク 1 は `No system files`。セットアップディスクなので
  DOS から `SETUP.EXE` を実行する必要がある。
- 既成の HDD 像（DOS 6.20 42MB、Windows 3.1 82MB）は IPL で止まる。HDI の
  FAT BPB は 1,024/2,048 B/セクタで、いまの 512 B/セクタ接続と合わない。
- 次: FreeDOS(98) から Windows 3.1 のセットアップを走らせる、または HDD の
  論理セクタを合わせる。
- 【訂正 2026-12-09】HDD 像の停止は BPB の 1,024/2,048 B/セクタだけでは説明できない。
  HDD の先頭には **NEC 固定ディスク起動メニュー 2.30** があり、LBA 0..15 を
  18 回読んだだけで止まる（`max_lba=15`）。パーティション（LBA 136）を読まない。
  ブートメニューが直接ハードウェアやキーボードを見ている可能性が高く、BIOS の
  論理セクタ対応だけでは直らない。
- 【追記 2026-12-09】NEC 固定ディスク起動メニューは、AH=84h の AL を 0x7F で
  マスクした値（HDD=0x00、FDD=0x10）を読み書きの DA/UA に使う。`find_drive98`
  で 0x00/0x10 を HDD0/FDD0 に対応させると、DOS 6.20 の HDD 像はパーティション
  （LBA 136）を読み、DOS の起動画面まで進む。ただし DOS カーネルが
  `I/O error` を出して止まる（次の調査）。
- 【追記 2026-12-09】AL マスク対応のあと、DOS 6.20 の HDD 像はパーティション
  （LBA 136）を読み、DOS の起動画面まで進むが、`I/O error` で止まる。
  INT 1Bh の記録は **読み 15 回・ジオメトリ 8 回・AH=14 が 2 回**だけで、
  LBA 136 より先を読まない。DOS カーネルは HDD コントローラを直接叩くため、
  pc98emu に HDD のハードウェア I/O ポートが無いことが次の壁。HDD 像を
  起動するには SASI/IDE のポート実装が必要（大きな追加）。
- 【訂正 2026-12-09】I/O ポートの記録では、SASI/IDE のポート（0x80..、
  0x430..、0x640..）へのアクセスは無かった。INT 1Bh の読みは成功しており、
  ブートセクタは LBA 0/136 だけを読んで、ルートディレクトリ（LBA 294）を
  読まない。次の壁は HDD コントローラではなく、AH=84h の戻り値
  （セクタサイズ/ジオメトリ）とブートセクタの CHS 計算。
- 【追記 2026-12-09】マスクした HDD 読み出し（AL の bit7=0）は CX:DX を
  リニアセクタとして扱うようにした。これで DOS 6.20 の HDD 像は
  ルートディレクトリ（LBA 294）と `IO.SYS`/`MSDOS.SYS` を読み、DOS 6.20 の
  起動画面まで進む。HDD 読みは 468 回、最大 LBA 21,025。DOSSHELL の画面や
  プロンプトまでは未確認（`CONFIG.SYS`/`AUTOEXEC.BAT` は A: の DOS を参照し、
  最後に `DOSSHELL` を実行する）。
- Windows 3.1 の HDD 像も同じ修正で DOS 6.20 の起動画面まで進む。HDD の
  `C:\WINDOWS\BOOTLOG.TXT` には `system.drv`・`keyboard.drv`・`mouse.drv`・
  `egcn4.drv`・`GDI.EXE`・`USER.EXE`・`DISPLAY.drv`・フォント・`setup.exe` まで
  `LoadSuccess` の記録があり、以前の起動は Windows 3.1 まで到達している。
  ホストの 500M サイクルでは `F800:1070` の BIOS トラップで止まり、画面は
  480ライン16色のため、いまの PPM（640x400 の bank 0 だけ）では確認できない。
- 【追記 2026-12-09】Windows 3.1 の HDD 像をホストで 1.5B サイクルまで走らせ、
  **Windows 3.1 のスプラッシュ**（Windows の旗と `Microsoft Windows 3.1`、
  下に日本語）が出るところまで確認した。画面は 640x400 16色（`egcn4.drv`）。
  GVRAM の PPM では色が黒/白の縞になり、16色パレット/描画の再現は不完全。
  スプラッシュのままプログラムマネージャには進んでいない（キー待ちか、
  さらに時間が必要）。スクリーンショット:
  `~/Project/pc98_os_disks/screenshots/win31_splash_host.png`。

## 2026-12-09 pcemu 実機の DOS/V でキーが 2 回入る（直した）

- 症状: MS-DOS 6.2V のプロンプトで、キーを 1 回押すと 2 文字入る
  （`dir` → `ddiirr`）。CRLF を 2 つに割っているのではなく、どのキーも 2 回。
- 原因: `pc_push_key` が BIOS のキー・バッファ（`0040:001A`）へ直接入れ、
  IRQ1 を上げていた。DOS/V は自前の INT 09h ハンドラ（JKEYB/BILING）を持ち、
  ポート 0x60 から読んだキーを同じバッファへ入れるので、1 回のキーが 2 回に
  なっていた。FreeDOS の Windows では VKD がポートを読むため、DOS の
  プロンプトほど目立たなかったと見ている（未確認）。
- 直し: `apps/pcemu/pc.c` の `pc_push_key` は、IVT[09h] が BIOS の入口
  （`F000:E090`）のときだけバッファへ入れる。ゲストが INT 09h を差し替えて
  いれば、ゲストのハンドラに任せる。
- ホストで確認: `scripts/host_cpu/run_pcemu2.c` を `pc.c`・`bios.c`・`vga.c`・
  `cpu386.c` と組んで、DOS/V の起動フロッピーを起動。直す前は
  `A:\>ddiirr` / `Bad command or file name`、直した後は `A:\>ver` /
  `MS-DOS Version 6.20` が 1 回ずつ。HDD 像は不要（FDD だけで 300M サイクル）。
- 実機で確認: `A:/pcemu/pcemu.sgx` を入れ替え、UART から `ver\r` を続けて
  送ると `C:\>ver` / `MS-DOS Version 6.20` が 1 回ずつ。F11 の `screen.txt` で
  画面を読んで確かめた。ユーザーの USB キーボードでも直ったとのこと（2026-12-09）。
- ついでに直したこと: 1 フレームに複数のキーが来ると、ゲストが 0x60 を読む前に
  次のスキャンコードで上書きされ、取りこぼしていた（UART から `ver\r` を
  まとめて送ると `\r` だけ残った）。`pcemu.c` に 64 個の待ち行列を作り、
  8042 の出力が空いているとき（`kbd_status` の bit0 が 0）に 1 フレーム 1 つ
  だけ渡す。実機で `ver\r` の 4 キーが全部通ることを確認。
- F11 で `A:/pcemu/ram1m.bin`（低 1MB）と `A:/pcemu/screen.txt`
  （80x25 の文字画面、2048 B）を出すようにした。SGX の実行中は `SHOT` が
  busy で使えないため、実機の画面を読む道具として足した。
- 分かったこと: `RSTOP`（ESC を送る）では pcemu は止まらない。ESC はゲストの
  キーとして渡る。止めるのは UART の F12（`ESC [ 24 ~`）か、実機の USB
  キーボードの F12。
- DOS/V の起動フロッピー: 手元のファイル
  の `AUTOEXEC.BAT` を `c:` に、`CONFIG.SYS` を
  `biling.sys`・`jkeyb.sys /106 jkeybrd.sys`・`nlsfunc` に変えたもの
  （`jfont.sys`・`jdisp.sys` を外す。入れると pcemu の VGA で真っ黒になる）。
- 未確認: Windows 3.1 の中（VMD/VKD）でのキー。マウスはまだ
  （`mouse=*vmd` を入れたイメージでも `i33= acmd= ard= apkt=0` のまま）。
- 【追記 2026-12-09】16色パレット/GVRAM を調べた。パレットは 16 色
  （黒・青・緑・シアン・赤・…・白）が正しく設定され、GVRAM の読み出しも
  正常。スプラッシュは色番号 0（黒）と 8（白）だけを使うモノクロ画面で、
  `egc=0`・`grcg=0`・bank 0・scroll 0。白黒の縞はモノクロのディザで、
  パレット/GVRAM の不具合ではない。Windows はスプラッシュの後で止まり、
  次の壁は EGC/表示ドライバの初期化（`egcn4.drv`）。
- 【追記 2026-12-09】ホストの `run_pc98` に 60Hz の `pc98_vsync_irq` を
  足して Windows 3.1 を再試行したが、スプラッシュのまま変わらなかった。
  スプラッシュ後の停止は VSYNC ではなく、EGC/表示 VxD（`egcn4.drv`）の
  初期化側と考えられる。

### 2026-12-09 Windows 3.1 の Program Manager まで（FPU #NM・GDC bit6・BIOS AH=30h）

- **目的**: PC-98 版 Windows 3.1（NEC OEM、HDD 像）をホストの
  `run_pc98` で 386 拡張モード起動し、Program Manager まで進める。
- **使った像**: `~/Project/pc98_os_disks/win31/hd/Microsoft Windows 3.1
  (NEC OEM edition with extensions).hdi`。EGC 16色は元の
  `display.drv=egcn4.drv` のまま。PEGC 256色は `PEGCV8.DRV` を SYSTEM に
  追加し、`SYSTEM.INI [boot] display.drv=pegcv8.drv` と
  `[display] WidthxHeight=640x400` にしたコピー。
- **ホスト実行**: `build/run_pc98 - 900000000 "||||\r" out.ppm "" <hdi> hd 4`
  （4MB RAM、HDD 書き込みあり、`PC98_FPU=1`）。AUTOEXEC から `WIN /3`
  （PEGC の bootlog は `WIN /B /3`）を実行。
- **原因と修正**:
  1. `WIN386.EXE` の FPU 検出で、`CR0.EM=1` のため `fninit` が
     #NM（INT 07h）になり、BIOS のダミースタブが同じ命令へ戻して
     無限ループしていた。`pc98_reset` で `CR0.EM` を落とし、387 互換
     FPU を搭載した PC-9821 相当として動かす。
  2. `PEGCV8.DRV` / `EGCN4.DRV` がパレット書き込み前に GDC ステータス
     （0x60/0xA0）の bit6 が 0→1 になるのを待つ。エミュレータは bit6 を
     返していなかった。VSYNC と同じ位相で bit6 を切り替える。
  3. `PEGCV8.DRV` は `INT 18h AH=30h`（BH=0x21/0x31）で CRT モードを
     設定するが、BIOS が未実装で無視していた。BH の bit5 で PEGC 256色
     （400/480ライン）、それ以外は EGC 16色にする。
  4. `0x6A` の 0x68/0x69 は画面数（2/1画面）だけを選び、ライン数は
     BIOS AH=30h か 0x9A8 で決める（0x68/0x69 で上書きしない）。
- **結果（ホスト）**:
  - EGC 16色（`egcn4.drv`）: `WIN /3` 900M サイクルで **Program Manager
    まで到達**。画面は 640x400 16色で、灰色のウィンドウ/グループアイコン、
    青い枠、白い文字セルが出る。HDD 読み 8,894 回、最大 LBA 132,827。
  - PEGC 256色（`pegcv8.drv`）: `WIN /B /3` 900M サイクルで
    `pegcv8.drv` と `progman.exe` の LoadSuccess、`pegc_256=1`・640x400・
    `pegc_pal` 正常。HDD 読み 10,446 回。Program Manager のウィンドウ/
    アイコンは出るが、**文字が横線**になる。
  - EGC の文字は**塗りつぶしの四角**、PEGC は横線になる。どちらも
    フォント/表示ドライバのテキスト描画（EGC/PEGC の BitBlt・パターン・
    フォント展開）が未解決。Program Manager の起動自体は PEGC の
    `BOOTLOG.TXT` の `LoadSuccess = progman.exe` で確認。
- **確かめた数字**: `test_pc98emu.py` **79/79**、`test_pegc.py` **62/62**、
  `check_style.py`（apps/pc98emu の 3 ファイル）**0 件**、
  `ninja -C build pc98emu` 成功、`build/sgx/pc98emu.sgx` **181,132 B**。
  HDD 像の書き込みは 16,847 バイト（`386SPART.PAR` のスワップ領域）で
  確認。画面: `~/Project/pc98_os_disks/screenshots/win31_progman_egc_host.png`、
  `win31_progman_pegc_host.png`。コードのコミット: `7fd651fe`。
- **未確認**: 実機（RP2350B）での Windows 3.1 起動、Program Manager の
  文字が読めること、マウス/キーボード操作、PEGC の 640x480 表示、実機の
  HDD 書き込み。実機は別エージェントが使用中のため触っていない。

### 2026-12-09 EGC の SFT/LENG ブロック転送（Program Manager の文字）

- **原因**: `EGCN4.DRV` は `0x4A4` の OPE に `0x0800`（SFT/LENG のシフト）を
  設定し、`0x4AC`/`0x4AE` の SFT/LENG で 1 ビットのフォントパターンを
  4 プレーンへ展開する。`egc.c` は SFT/LENG を保存するだけで、CPU の
  書き込みをそのまま 4 プレーンへ書いていたため、文字セルが塗りつぶしに
  なっていた。
- **実装**: NP2（Neko Project II）の `memegc.c`/`egc.c`（BSD 系）の
  `egcshift()`、`egcsftb_*()`、`shiftinput_byte()` の考え方を `egc.c` に
  移植した。`g_es.buf[544]` の「1 ソースバイト + 4 プレーン」配置、
  `srcmask`、`pat`/`last`、`func`/`remain`/`stack`、`k_bytemask_*` を使う。
  `0x4AC`/`0x4AE` の書き込みで `egcshift()` を呼ぶ。
- **結果**: EGC 16色の `WIN /3` 900M サイクルで、Program Manager の
  文字が**ビットマップの字形**で出る（以前は塗りつぶしの四角）。
  画面は 16 色、灰色のグループアイコン、青い枠、文字。HDD 読み 8,894 回、
  最大 LBA 132,827。PEGC 256色の文字は横線のままで、PEGC 側の
  ROP/ブロック転送は別途。
  【訂正 2026-12-09】PEGC 256色の文字は横線ではなく、字形として
  読める（下の 2026-12-09 PEGC の節）。
- **数字**: `test_pc98emu.py` **79/79**、`test_pegc.py` **62/62**、
  `ninja -C build pc98emu` 成功、`build/sgx/pc98emu.sgx` **184,832 B**。
  `check_style.py apps/pc98emu/egc.c` は **0 件**（2026-12-09 に
  一括修正）。
- **画面**: `~/Project/pc98_os_disks/screenshots/win31_progman_egc_host.png`
  （読みやすい画面）、`win31_progman_egc_solid_text.png`（以前の塗りつぶし）、
  `win31_progman_pegc_host.png`（PEGC の横線）。
- **未確認**: 実機（RP2350B）での起動、マウス/キーボード操作、PEGC の文字。

### 2026-12-09 PEGC 256色の ROP ブロック転送（文字の確認）

- **追った**: Windows 3.1 PEGC 256色ドライバの E0000 レジスタを
  `PC98_PEGC_TRACE` で記録した。`E0100=01`（プレーン）と `00`
  （パックト）を切り替え、文字は `E0108=0x90XX`（bit15=1 の
  1 パレット x32、bit12=ROP、bit8=0 の VRAM 読み）、`E0110` の
  ブロック長、`E0112/E0113` の read/write シフト、`E0120..` の
  パターンを使う。
- **確認**: `WIN /3` の 900M サイクルで、PEGC 256色の Program Manager
  の文字が **黒/白の字形** で読める。`WIN /B` の画面は白/黒で、
  同じ字形が出る。以前の「横線」は 1 倍の文字ストロークを横線と
  見誤ったもの。PEGC の ROP/ブロック転送は `pegc_planar_word_wr`
  で動作している。
- **画面**: `~/Project/pc98_os_disks/screenshots/win31_progman_pegc_host.png`
  （読みやすい黒/白）、`win31_progman_pegc_bootlog_host.png`
  （`WIN /B` の白/黒）、`win31_progman_pegc_640x480_host.png`。
- **数字**: `test_pc98emu.py` **79/79**、`test_pegc.py` **62/62**、
  `check_style.py` **0 件**（`pc98.c`/`egc.c`）、
  `pc98emu.sgx` **184,832 B**。
- **ツール**: `apps/pc98emu/pc98.c` に `PC98_PEGC_TRACE`（E0100..E011F、
  E0004/E0006 の書き込みを表示）を追加。`PC98_PEGC_TRACE` 付きの
  `build/run_pc98_pegctrace` で記録した（5,121 行）。
- **未確認**: 実機（RP2350B）での PEGC 256色の文字、マウス/キーボード。

## 2026-12-09 pcemu の PS/2 マウス（MOUSE.COM 8.21J）と Windows 3.1 のクリーンインストール（途中）

- **PS/2 マウス**: DeskPower の `MOUSE.COM` 7.04 は PS/2 を見つけられない
  （`Microsoft Mouse not found`）。Windows 3.1 の `MOUSE.CO_`（SZDD、展開後
  64,523 B）を `EXPAND` すると **8.21J** になり、PS/2 に対応していた。
- 8.21J が動くには 2 つ足りなかった:
  - 8042 の aux 応答（`0xFA`/`0xAA`）でも **IRQ12** を上げる
    （`kbd_aux_push`。上げないと初期化で止まる）。
  - BIOS の **INT 15h AH=C2**（PS/2 ポインティングデバイス、AL=0..7）と、
    機器リスト（0040:0010）の bit2（マウスあり）。8.21J は 8042 を直接ではなく
    C2 で初期化していた（`acmd=0` のまま Installed になる）。
  - 実機の DOS/V で `INT33=1684:0084`（MOUSE.COM のハンドラ）になり、
    マウスを動かすと `apkt`/`ard` が増えた。Windows 側は未確認。
- **SZDD の展開**: `MOUSE.CO_` のヘッダは 8 B シグ + 2 B + 4 B サイズ
  （サイズはオフセット 0x0A）+ 1 B。データは 0x0F から。LZSS のウィンドウは
  0x20 で初期化。ヘッダを 14 B と誤解すると壊れる。
- **FAT12 の書き方**: データ開始（33 セクタ）をバイトとして足してはいけない。
  `(data_start + (cluster-2)) * 512` が正しい。33 B ずれたため、MOUSE.COM が
  「Bad command or file name」になった。
- **速度**: DOS のプロンプト約 310 万 cycles/s、Windows 標準モード
  （`WIN /S`）約 142 万、386 拡張モード約 20.8 万。gprof では
  `pc_mem_rd` 33%・`exec_string` 16%・`rd32_phys` 15%。拡張モードは
  ページング付きメモリアクセスが支配的。標準モードは 7 倍速い。
- **標準モードの停滞**: 暴走ではなく、スプラッシュのまま。IP は線形
  `0x1112E7` 付近（DOSX.EXE の文字列コピー）を回っている。VGA を PPM に
  落とすと、中央のシアンの箱は Windows のスプラッシュ（旗と日本語）だった。
  実モードの IVT を `idtr_base` から読んでいた疑いは線形 0 固定に直したが、
  この停滞は変わらなかった（原因は別）。
- **拡張モードの停滞**: 富士通の拡張フォントのダイアログ（システム設定が
  削られているため）。ユーザー判断で Windows 3.1 のクリーンインストールへ。
- **クリーンインストール（途中）**: DeskPower の `WIN31`（DOS/V 版の
  セットアップ一式、381 ファイル 17.2 MB）を 24 MB の FAT16 イメージ
  （hd1 = D:）に入れ、C: を `FORMAT /Q` して `D:\SETUP.EXE` を実行。
  SETUP は
  **「このシステムには Windows 3.1 を組み込むことができません。
  MS-DOS 5.0/V を使用して下さい。」**
  で終了した。起動した DOS は MS-DOS 6.2V だが、富士通の DOS/V 環境
  （OAK の FJFPV/FJIAE/FJOAK など）が無いためと見ている（未確認）。
- **実機**: 別のエージェントが使うため、2026-12-09 06:30 以降は
  シリアルを触っていない。`A:/pcemu` に試しの起動イメージが残っている。
- ホスト: `test_cpu386_unit.py` 96/96、`test_pcemu.py` 9/9、
  `check_style.py` 0 件。コミットはこの節のあと。

## 2026-12-09 pc98emu の実機 Windows 3.1（4MB の壁・TLB・ABI 5.40）

- **ユーザー指示（α3 パッチ①）**: α3 からいままでのエンハンスは
  「α3 パッチ①」として次のリリースに含める。pc98emu の α3（ABI 5.36）と
  α4（5.37+）の両対応はやめ、**新しい ABI（5.40）だけでビルド**する。
  `SGX_APP_ABI_MINOR=36`・`fallback_file_select()`・`abi_minor` 分岐・
  古い API の NULL チェックを削除した。`pc98emu.sgx` は 186,860 B、
  ヘッダ ABI 5.40。**実機への転送はしていない**（ファームを 5.40 にしてから）。
- **実機の配備**: `A:/win31/hd/win31.hdi`（85,651,456 B。元
  `~/Project/pc98_os_disks/win31/hd/Microsoft Windows 3.1 (NEC OEM edition with extensions).hdi`
  のコピーで、元は未変更）、`A:/win31/win31.e98`（`ram_kb=4096`・`boot=hd0`・
  `sound=86`・`mouse=on`）。起動は
  `RBRUN A:/pc98emu/pc98emu.sgx<TAB>A:/win31/win31.e98`。
- **4MB の壁**: 実機の PSRAM は空き合計 5.6MB でも、最大の連続した空きが
  3.78MB のことがある（FRB の 4 ページ・FS キャッシュ・filer の小さい
  確保が分断）。4MB の RAM + 補助 650KB = 4.86MB の 1 回確保が失敗する。
  **3MB/3.5MB では Windows が標準モードを選び、DOSX で落ちる**
  （ホストでも同じ、`CS=0070:12xx`、`WIN /S` も同じ）。この Windows 3.1 は
  **4MB の 386 拡張モードだけ**が動く。
- **RAM の 2 分割**: `pc98.c/h` に `pc98_set_ram_split()` を追加。1 つの
  連続ブロックが取れないとき、RAM を下 3MB + 上 1MB に分け、線形アドレス
  `ram_split` で切り替える。ホストで 3MB+1MB に分けても 600M 歩で
  Program Manager まで行く（`/tmp/opencode/split600.log`）。実機の分割走行は
  スプラッシュで止まったまま（原因未確認）。単一ブロックが取れた回は
  `WIN` まで進んだ。
- **速さ**: 実機は約 **17〜18 万サイクル/秒**（TLB 前、Windows 386 モード）。
  Program Manager まで約 **6 億サイクル**なので約 1 時間。機械（CPU 状態）は
  SRAM の `sgx sram`（前回 `0x20057180`）にあり、+44 が EIP、+56 が cycles。
  SWD で 2 回読むと進み具合が分かる。
- **ボトルネック**: gprof（`-pg`、500M 歩）で `pc98_mem_rd` **52.6%**、
  `rd32_phys` **12.2%**。5 億歩で 38 億回のメモリ読み。ページングの 2 段
  ページ歩きを **1 バイトごと**に行っていた。
- **TLB**: `apps/lib/cpu/cpu386.{c,h}` に 128 エントリ（4KB ページ、
  ダイレクトマップ）。CR3/CR0/CR4 の書き込み、INVLPG、ページテーブル
  （PTE）への書き込みで捨てる（`pt_map` で検出）。A/D ビットの更新は
  ページ歩きの中では捨てない。ホストの Windows 4MB 600M 歩:
  **100.4 秒 → 30.4 秒（3.3 倍）**。Program Manager の画面は同じ
  （`/tmp/opencode/tlb600_g0.png`）。
- **ARM の `pc98_machine_t`**: TLB で **7,360 B**（約 2KB 増）。実機で
  `sram(pc=1 fast=1 synth=1)` のままか（`pc=0` の PSRAM 落ちがないか）を
  要確認。落ちるなら TLB を 64 エントリに減らす。
- **試験**: `test_cpu386_unit.py` **96/96**、`test_pc98emu.py` **83/83**
  （分割 RAM の 4 件を追加）、`test_pegc.py` **62/62**、
  `check_style.py` **0 件**（pc98emu・cpu386）。
- **未確認**: 実機の TLB 後の速さ、実機の `sram(pc=1)`、分割 RAM の実機
  386 モード、実機の HDD 書き込み（`386SPART.PAR`）、標準モードの DOSX。
- 申し送り: `HANDOFF_pc98emu_win31_2026-12-09.md`。

## 2026-12-09 pcemu の Windows 3.1 クリーンインストール（DOS/V チェックで停止）

- DeskPower の `WIN31`（DOS/V 版 Windows 3.1 のセットアップ一式、381 ファイル
  17.2MB）を 24MB の FAT16 イメージ（hd1 = D:）にして実機へ送り、C: を
  `FORMAT /Q` して `D:\SETUP.EXE` を実行した。SETUP はすぐに終了し、
  画面に（JIS を解読）
  **「このシステムには Windows 3.1 を組み込むことができません。
  MS-DOS 5.0/V を使用して下さい。」**
  と出た。起動 DOS は MS-DOS 6.2V だが、SETUP は DOS/V 環境を認識していない。
- JFONT だけを入れるとテキストモードのまま `ver` は `MS-DOS Version 6.20`
  （`/V` は付かない）。JDISP を入れるとモード 12 になるが、**VGA の VRAM が
  ほぼゼロ**（4 プレーン各 2 バイトだけ非ゼロ）で画面は真っ黒。JDISP の描画は
  pcemu の VGA に乗っていない（VESA か独自のモードと見ている、未確認）。
- OAK の `FJFPV.SYS` / `FJIAE.SYS` を入れると
  「display driver is not installed」「KKCFUNC.SYS is not installed」と出る。
  DOS/V 環境には **JFONT / JDISP / KKCFUNC（+ OAK）** が要る。
- つまり、この日本語 SETUP を通すには、JDISP の描画を pcemu の VGA で
  再現するか、SETUP の DOS/V チェックを外すか、DOS/V 環境込みの元の
  DeskPower システムを復元する必要がある。
- 実機の pcemu は 5.40（TLB・属性/Shift_JIS 表示・PS/2 マウス）。DOS/V の
  かたかなが正しく出ることをユーザーが確認。pc98emu は Program Manager まで
  到達（アイコン/文字の化け・マウス非連動は pc98emu 側の課題）を確認して停止し、
  元のエージェントへ戻した。

## 2026-12-09 pcemu の DOS/V でキーが数文字で止まる（直した）

- 症状: DOS/V のプロンプトで 3 文字まで入り、4 文字目が無反応になったり、
  ゲストが固まる。Num Lock の LED はトグルする（ファームまでは届いている）。
- 原因: 8042 の出力（ポート 0x60）をキーボードと PS/2 マウス（aux）で
  共有しているのに、aux を先に返し、aux の IRQ12 をキーの有無と無関係に
  上げていた。マウスドライバが aux を読まない（`apkt` は増えるが `ard=0`）
  状態で、キーが aux にふさがれ、キーボードの IRQ1 と aux の IRQ12 が
  競合してゲストが止まった。
- 直し: `kbd_out_kind` を導入し、出力は「キー / aux / 8042 の応答」の
  どれか 1 つだけにした。そのバイトを出したときだけ対応する IRQ を上げる。
  キーが来たら aux を押しのけてキーを先に出す（aux は後回し。マウス側は
  取りこぼすことがあるが、キーボードは止まらない）。pcemu のキー取り出しも
  「キーが出力に無ければ渡す」に変えた。
- 確認: ホストで 2M サイクルごとに `pc_mouse_update` を呼びながら
  `dir` / `cd` / `ver` を打ち、全部通ることを確認。実機で 5 文字以上打っても
  止まらないことをユーザーが確認（2026-12-09）。Num Lock はファームが LED を
  変えるだけで、ゲストには文字を出さない（正常）。
- 未確認: Windows 標準モードの起動（スプラッシュから先）。実機の
  Windows は古い DeskPower の像が残っている可能性がある。

## 2026-12-09 EGC の ROP 順と 16bit ブロック転送（Program Manager のアイコン）

- **ROP の真理値表の順**: PC-98 の EGC の ROP は
  (shifter, destination, pattern) の順（0xF0 = shifter のコピー、
  0xCC = destination のコピー、0xAA = pattern の塗り）。実装は
  (pattern, source, destination) の順で、0xAA が destination の
  コピーになっていた。このため Windows 3.1 のパターン塗りが
  デスクトップの黒塗り・アイコンの縞になっていた。`egc_rop8` の
  添字を `(src << 2) | (dst << 1) | pat` に直した。
- **16bit のブロック転送**: EGCN4.DRV はアイコンのビットマップを
  16bit 書き込みで送る。CPU は 16bit 書き込みを 2 回の 8bit に
  分けていたため、EGC の SFT/LENG のシフトがバイト単位になり、
  アイコンが斜めの縞になっていた。`egc.c` に NP2 の `egcsftw_*`・
  `shiftinput_incw/decw`・`egc_write_word` を追加し、`cpu386` に
  `write16` コールバックを足した。`wr16_lin` は GVRAM のリニア番地
  （`0xA8000..0xBFFFF` / `0xE0000..0xE7FFF`）のときだけコールバック
  し、それ以外は従来の 8bit 経路（ページテーブルの A/D・TLB 破棄を
  通す）。最初はすべての 16bit 書き込みをコールバックし、事前に
  `lin_to_phys` したら起動がスプラッシュで止まった（ページ変換の
  副作用）。GVRAM の範囲だけに限って直った。
- **画面**: ホストの `WIN` 4MB 600M 歩で、デスクトップ・
  ウィンドウ枠・メニュー・アイコンが正しく出る
  （`/tmp/opencode/word2.ppm.gvram.ppm`・`word2_g0.png`）。
  アイコン名の一部が灰色の縁取りに見えるのは、Windows の
  非選択/無効の色（メインのタイトルバーも灰色）と見ている。
  実機で要確認。
- **試験**: `test_cpu386_unit.py` **96/96**、`test_pc98emu.py`
  **83/83**、`test_pegc.py` **62/62**、`check_style.py` **0 件**。
  EGC の FGC の試験は ROP=0xAA（パターン塗り）に直した。
- **ビルド**: `build/sgx/pc98emu.sgx` **192,284 B**、ABI 5.40。
- **未確認**: 実機の画面（pcemu が使用中）、アイコン名の灰色、
  PEGC 256色のアイコン。

## 2026-12-09 DeskPower のフォント/設定の復元（D: イメージ + FONTCITY）

- 旧像の `SYSTEM.INI`（2,145 B）は VGA（`vga.drv` / `vddvga30.386`）に差し替え、
  富士通の `vkkfncd.386` / `viasd.386` / `vddd.386` をコメントアウトしたもの。
  BACKUP の元 `SYSTEM.INI`（2,408 B）は **CL-GD5426（`64k_1024.drv`、800x600x64K）**
  と富士通の VxD・`msgmode.dll` を使う。フォントのダイアログはこの差し替えで
  富士通の拡張フォント（FONTCITY / FJFONT / vkkfncd）が欠けたため。
- BACKUP の `DOS`（9.7MB、`KKCFUNC.SYS` / `$IAS.SYS` など）、`FJFONT`（328KB）、
  `OAK`（1.3MB）、`FONTCITY`（9.8MB）を **24MB の FAT16 D: イメージ**
  （`fontdrv.img`、10,685/12,239 クラスタ）に入れた。`SYSNEW` に
  `VKKFNCD.386` / `VIASD.386` / `MSGMODE.DLL` と、VGA のまま富士通の
  **フォント VxD だけ有効**にした `SYSTEM.NEW`（2,170 B）を置いた。
- 起動フロッピー `dosv_font.img`: 旧の最小 DOS/V（BILING / JKEYB / HIMEM）で、
  AUTOEXEC が `D:\FONTCITY` を `C:\FONTCITY` へコピーし、`D:\SYSNEW` の
  SYSTEM.INI / VxD を C: へ入れて `WIN` を起動する。
- ホスト（旧 C: 像 + D: + フロッピー）: Windows は mode 12 のスプラッシュまで。
  マウスの aux は読めている（`ard` 約 390）。900M サイクルではフォントの
  ダイアログ/デスクトップまで届かなかった（ホストの像は実機と同一ではない）。
- 32MB 版の転送は実機のリセットで中断（2MB で停止）。24MB 版を送り直して
  実機で試す。`dosv_full.img`（D: の DOS/V ドライバ全部 + SYSTEM.NEW）も
  作ってあるが、ホストでは同じくスプラッシュまで。
- 未確認: 実機で FONTCITY コピー後にフォントのダイアログが消えるか、
  vkkfncd/viasd を有効にした VGA で Windows がデスクトップまで行くか。

### 2026-12-09 EGC のアイコン名の灰色（word の ROP の FGC/BGC）

- 折り返しアイコン名の 1 行目だけ灰色だった。word 経路の ROP が
  パターンレジスタ (`g_es.pat`) だけを使い、FGBG の前景/背景色
  (FGC/BGC) を無視していた。8bit 経路と同じ `egc_pattern_byte` で
  パターンを作るように直した。
- 結果: 1 行目のラベルが黒に戻り、メインのタイトルバーも青くなった
  （`/tmp/opencode/lab2_g0.png`）。残り: MS-DOS プロンプトと
  Windows セットアップの 2 行目ラベルの一部の字形（ビットシフト）。
- 試験: `test_cpu386_unit.py` **96/96**、`test_pc98emu.py` **83/83**、
  `test_pegc.py` **62/62**、`check_style.py` **0 件**。
  `build/sgx/pc98emu.sgx` **192,400 B**、ABI 5.40。

### 2026-12-09 EGC の 16bit 読み出しと 2 行目ラベルの調査

- **2 行目ラベルの欠け**（MS-DOS プロンプト・Windows セットアップ）を
  追った。EGC の word 書き込みと ROP は正しく、欠けた文字の CPU データ
  （字形）が 0 だった（「プ」の後が 0）。GVRAM の 16bit 読み出し
  （フォントキャッシュ）を疑い、NP2 と同じ word リード
  `pc98_egc_word_rd` と CPU の `read16` を追加した。画面は変わらず、
  読み出しは原因ではなかった。
- 残る欠けは **英語の 1 行目の後の日本語 2 行目** の字形データが 0 の
  ため。GDI/フォントキャッシュ（DBCS フォントの切り替え）側で、
  EGC のレジスタではない。次はフォントキャッシュの読み書きを追う。
- **試験**: `test_cpu386_unit.py` **96/96**、`test_pc98emu.py` **83/83**、
  `test_pegc.py` **62/62**、`check_style.py` **0 件**。

### 2026-12-09 2 行目ラベルのフォント（字形は在る・切り替え後が 0）

- HDD 像の `WINDOWS\SYSTEM` に `SYSJFIX.FON` 5,392 B・`SYSJPRO.FON`
  7,168 B・`OEMJFONT.FON` 5,184 B・`OEMNFONT.FON` 7,120 B がある。
- 「コントロール」の 1 行目には **ロ・ン** が入っており、これは正しく
  出ている。欠ける「プロンプト」「セットアップ」の字も同じフォントに
  在る。字形データの欠落ではなく、**英語 1 行目の後に日本語 2 行目へ
  切り替わるときのフォントキャッシュ**（GDI/ドライバ側）で 0 になって
  いる。EGC のレジスタ・word の読み書きではない。
- 次はフォントキャッシュの GVRAM バンク（0xA6 のアクセスバンク）の
  読み書きを追う。EGC の word リード・ライトは実装済みで、ホストの
  試験は 96/96・83/83・62/62。

### 2026-12-09 実機テスト（193,636 B・ABI 5.40・TLB/EGC 修正版）

- `A:/pc98emu/pc98emu.sgx` **193,636 B（ABI 5.40）** を配備し、
  `RBRUN A:/pc98emu/pc98emu.sgx<TAB>A:/win31/win31.e98` で起動。
- 起動ログ: `sram(pc=1 fast=1 synth=1)`、`arena=4746KB`（4MB の
  **単一ブロック**、分割なし）、HD0 HDI（1230x8x17）。ファームは
  5.40 のアプリを受け付けた。
- DOS/AUTOEXEC/`WIN` まで約 **40 秒**（TLB 前の約 2.5 分から短縮）。
  GVRAM はスプラッシュ（nz 25,973）→ **灰色のデスクトップ**
  （nz 32,158、bank 0。bank 1 は 0）まで進んだ。
- 実機の画面は**黒＋システムカーソル**。GVRAM の灰色（bank 0）は
  sgnano の画面に出ていない。表示バンク（0xA4）が 1（空）で、
  見えているページが黒い段階と見られる（デスクトップは隠れた
  ページに描かれている）。
- **F12 でファイラーに戻った**（アプリは応答。`A:/pc98emu` の一覧）。
  Program Manager の窓は今回の時間内には確認できなかった。
- **未確認**: 表示バンクの切り替え後の PM、黒画面の原因（見えて
  いるページか、アプリの表示経路か）。実機はテスト後に解放した。

### 2026-12-09 PEGC 256色の 1024 バイト/行ピッチ（横線の原因）

- **原因**: Windows 3.1 の PEGC 256色（1画面）は、GDC PITCH を 128 に
  して横 1024 ドットとして描く（PC-9821 の PEGC 資料）。ゲストの
  VRAM は **1 行 1024 バイト**で、640 画素の右に 384 バイトの余白が
  ある。こちらは 1 行 640 バイトとして表示していたため、行がずれて
  文字が横線に見えていた。`win31_hd_pegc3.hdi` の生 VRAM を 1024
  ピッチで描き直すと、メニューの日本語が読めることで確かめた。
- **直した**: `pegc_compact_off()` で 1 画面のときだけ
  `y = lin / 1024`、`x = lin % 1024` を求め、`x < 640` の画素だけを
  640 バイト/行の FB に詰める。平面アクセスは A8000/B0000 の
  ウィンドウを 512KB のリニア番地として扱い、`pegc_fb_at()` で
  ページと詰め先を決める。2画面（640x400）は 640 バイト/行のまま。
- **パターン**: 資料（satotomi の PEGC 解説）に合わせて、E0108
  bit15=1 のパターンは **E0120 + 画素*4** の 4 バイト単位に直した。
  E010A は読み出しの比較だけに効くので、書き込み経路から
  「AP and D and C1」の分岐を外した。
- **確認**: ホストの 900M 歩で、メニュー（アイコン/オプション/
  ウィンドウ/ヘルプ）とアイコンが読める
  （`/tmp/opencode/final900.png`）。以前の横線は消えた。
- **試験**: `test_pc98emu.py` **84/84**、`test_pegc.py` **62/62**、
  `test_cpu386_unit.py` **96/96**、`check_style.py apps/pc98emu/pc98.c`
  **0 件**。`build/sgx/pc98emu.sgx` **194,256 B**。
- **残り（未解決）**: 窓の背景・枠・タイトルバーが黒い。ドライバは
  PATCOPY の ROP=0xAA とパターンを設定するが、こちらの
  `pegc_planar_word_wr` / `pegc_vram_wr` に書き込みが届かない。
  E0108=0xAA のときの ES はセレクタ 0x154F、ベース **0x80621000**。
  CR3=0x0025E000 でページ変換すると **物理 0x00313000**（ゲスト RAM）
  で、PEGC の FB ではない。VxD のシャドウバッファらしい
  （0x300000 からのダンプは字形/ビットマップに見える）。ROP=0xAA の
  設定は 98 回あるが、DI=0/1 の小さなものだけで、大きな背景塗りは
  無い。背景は透明（デスクトップの黒）に見える。次は GDI のブラシ
  実現（RealizeBrush）と VxD `vddn.386` のシャドウ転送を追う。
- **未確認**: 実機（pcemu が使用中）。2画面の 640x400 表示。

### 2026-12-10 実機 PEGC 256色（194,256 B）と PSRAM の壁

- **配備**: `A:/pc98emu/pc98emu.sgx` **194,256 B**（md5
  `a991b74b3f1c7958f294d868d40f43a0`、ローカルと一致）。
  `A:/win31/win31.e98` は `hd/win31.hdi`、`ram_kb=4096`、`mouse=on`。
- **起動**: `sram(pc=1 fast=1 synth=1) arena=4746KB`、HD0
  （1230x8x17）。FB は `0x15000000`/`0x1504B000`。約 80 秒で
  Windows 3.1 のスプラッシュが出た。
  **【訂正 2026-12-10】** これは **EGC 16色**（`RSTAT` 診断で
  `egc=0 gfx=1 text=0 pegc=0 line=0`、`gz0=25973`）。生の FB を
  8bpp として読むと CLUT4 の 2 行分が横に並び、スプラッシュが
  2 つに見えた。実際の画面は 1 枚。PEGC 256 はまだ有効になって
  いない。
- **停止**: 約 3〜4 分でアプリが終わり、ファイラーは `ftask=0` の
  まま戻らなかった。F12 でファイラーに戻った。Program Manager までは
  届いていない。停止時のシリアルログは取れていない（不明）。
- **2 回目**: `pc98emu: out of PSRAM (4859904 B)` で起動できず。
  `MEM` は framebuffer 0..3（各 614,400 B）と sgnanoime
  1,051,648 B + 262,144 B が残り、空き **2,267,556 B**
  （最大 2,260,944 B）。SWD で `g_mode=1`（CLUT8）、
  `fb_npages=4`、`app_fb=0x15000000` を確認。`fb_release` は
  「表示中」で断られている。
- **IME**: `S:/SystemSettings/SystemSettings.cfg` の `ime=ja` を
  `ime=` にしても `sgnanoime` は読み込まれたままで、空きは増えな
  かった。設定は元に戻した。
- **復帰**: ファイラーから Shift+F12 → ↑ → Enter の watchdog 再起動で
  `A:/pc98emu` に戻した（`ime=ja` に戻した）。実機は解放。
- **未確認**: 停止の原因（ゲストの triple fault / アプリの異常終了）、
  スプラッシュの 2 重、PSRAM を空けた後の Program Manager。
  次は冷たい電源断で PSRAM を消すか、IME の辞書を外して
  4.86MB の連続ブロックを確保し、シリアルログを取りながら再実行する。

### 2026-12-10 実機の再実行（788 秒）と黒画面の原因（表示モードの不一致）

- `PANICTEST` の watchdog 再起動で PSRAM を解放したところ、`sgnanoime`
  も外れて空きが **5,643KB**（最大 5,638KB）になり、`pc98emu` が
  **起動できた**（`[fb] released framebuffer` → `[fb] allocated 2 page(s)`）。
- アプリは **788.462 秒（約 13 分）** 動作した。`RSTAT` の診断は
  `egc=0 gfx=1 text=0 pegc=0 line=0 gz0=25973 gz1=0` で、最後まで
  **EGC 16色**。PEGC 256 には切り替わらなかった。
- 実機の画面は**黒＋システムカーソル**。`CORESTAT` は `mode=CLUT4`。
  SWD で `fb_base=0x15000000`、`fb_disp_i=0`、`fb_npages=2`、
  `fb_mode` は **0/1（RGB555/CLUT8）** で **CLUT4 (2) ではない**。
  `render.c` の `fb_hidden` は 0。FB には EGC のスプラッシュが
  入っている（`gz0=25973`）。
- したがって黒画面は PC-98 の画面ではなく、**アプリの EGC FB
  （CLUT4）と sgnano の描画モード（CLUT8）の不一致**。CLUT8 の
  パレットでは FB の 0x33/0x44 が黒になる。`set_mode(4)` の戻り値と、
  描画側の `fb_mode` への反映を確認する必要がある。
- 実機は F12 で停止し、`A:/pc98emu` に戻した。設定は
  `lang=ja`/`ime=ja` のまま（`SystemSettings.cfg` は元に戻した）。
- **未確認**: PEGC 256 への切り替え（デスクトップまで行かない）、
  `set_mode(4)` が描画の `fb_mode` に反映されない原因。

### 2026-12-10 実機のスプラッシュ表示（`fb_hidden` の修正）とマウス

- **【訂正 2026-12-10】** 黒画面の主因は、EGC の CLUT4 と描画の CLUT8 の
  不一致ではなく、**遠隔コマンド（`STAT`/`LIST` など）の「FB を隠す」処理が
  戻らず、`render.c` の `fb_hidden` が 1 のまま残っていたこと**。
  `set_mode(4) = ok` でも `fb_hidden=1` では FB が出ない。
- `pc98emu.c` の `render_pc98()` で、毎フレーム
  `sgx->set_fb_visible((gfx_on || want_256) && !display_off)` を呼ぶように
  した（**194,388 B**）。これで遠隔コマンドの隠しが残っても次のフレームで
  FB が戻る。
- **実機**: `PANICTEST` 後は単一 4.86MB ブロックで起動（`split` なし）。
  DOS のキー待ちにスペースを 1 つ送ると `pc98emu: set_mode(4) = ok`。
  実機の画面に **Windows 3.1 のスプラッシュ**が出た。SWD で FB を
  CLUT4 として読むと、スプラッシュが **1 枚**（以前の「2 つ」は
  CLUT4 を 8bpp と読んだ誤り）。
- **マウス**: マウス操作でアプリが終了する。PC-98 バスマウス（IRQ 13）と
  ゲストの `SYSTEM.INI [mouse] intno=6`（PS/2）の不一致が疑わしい。
  画面の確認が済んだら `.e98` を `mouse=off` にして切り分け、必要なら
  PS/2 マウス（8042 aux）を実装する。
- **未確認**: スプラッシュから Program Manager／PEGC 256 への切り替え
  （実機はアプリ実行中）。実機はテスト後に解放する。

### 2026-12-10 実機の続き（スプラッシュ→黒）

- スプラッシュ表示から約 20 分後の FB（`0x15000000`、307,200 B）は
  **全ゼロ**。デスクトップ移行で FB が消え、ゲストの描画が入らない。
  アプリは `RSTAT 1` のまま **1696 秒**動き、F12 で停止した。
- 画面は黒＋システムカーソルに戻る。`set_mode(4)` 自体は `ok` で、
  スプラッシュは表示できた。残る黒は **VxD の背景塗り**（前节）と、
  **PEGC 256 に切り替わらない**（`pegc=0`）こと。
- 実機は `A:/pc98emu` に戻した（`lang=ja`/`ime=ja` のまま）。
- **マウス**: 操作で終了する。PC-98 バスマウス（IRQ 13）と
  ゲストの PS/2（`[mouse] intno=6`）の不一致が疑わしい。次は
  `.e98` を `mouse=off` にして画面を切り分け、PS/2 を実装する。

## 2026-12-19 デバッグプローブが 2 台のとき

2 台目のプローブ（別の基板）がつながると、OpenOCD がそちらを開き、`check_cores.sh` が NG になった。書き込みの道具も同じで、
別の基板へ書くおそれがあった（今回は読んだだけで、書いていない）。

- `scripts/probe.cfg` を足した。コンソールの口（`SGNANO_TTY`、既定 `/dev/ttyACM0`）と同じ USB のシリアルのプローブだけを開く。
  `SGNANO_PROBE=<シリアル>` でも指名できる。口が無く 2 台以上あるときは止まる。
- `flash_swd.sh`・`flash_chunks.sh`・`check_cores.sh`・`test_device.py` など、プローブを開く 10 本はこれを読む。手で OpenOCD を打つときも
  `-f interface/cmsis-dap.cfg` の代わりに `-f scripts/probe.cfg` を使う。
- `ttyACM` の番号はつなぎ直すと入れ替わることがある。怪しいときは遠隔の `PING` で、どちらが sgnano かを確かめる。

## 2026-12-19 デバッグプローブだけが USB で応えなくなったとき

書き込みの途中で OpenOCD が進まなくなり、止めたあとも `CMSIS-DAP command CMD_INFO failed` が続いた（`lsusb` には出る）。
基板ではなくプローブの側。そのプローブの USB デバイスへ `USBDEVFS_RESET`（ioctl 0x5514）を送り、もう 1 度書き込んだら戻った。
抜き差しは要らない。プローブが 2 台あるので、`/sys/bus/usb/devices/*/serial` で見分けてから送る。**戻ると `/dev/ttyACMn` の
番号が変わることがある**（ttyACM1 -> ttyACM2）。`timeout` で書き込みのスクリプトを止めると OpenOCD だけが残るので、
残っていないかも見る。
