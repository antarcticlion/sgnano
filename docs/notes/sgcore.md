# sgcore（ヘッドレス構成）

画面・音・MIDI を持たず、シリアルのシェル `sgsh` を中心に使う構成。RP2350A / RP2350B の両方で動き、PSRAM が無くても
SRAM だけで動く。カーネルは隣のリポジトリ `../M33BEATOS`（SMP 版）で、両コアにタスクを配る。ソースは `sgcore/`、
シェルとファイルの層は `src/` のものをそのまま使う。

## 2026-12-19 初めの版

### 組み方と種類

`scripts/build_sgcore.sh`（全部）か `scripts/build_sgcore.sh b47`（1 つ）。`build_sgcore/` に出る。

| UF2 | チップ | PSRAM の CS | コンソール |
|---|---|---|---|
| `sgcore-rp2350a-cs0.uf2` | RP2350A | GP0 | GP26 (TX) / GP27 (RX) |
| `sgcore-rp2350b-cs0.uf2` | RP2350B | GP0 | GP44 (TX) / GP45 (RX) |
| `sgcore-rp2350b-cs47.uf2` | RP2350B | GP47 | GP44 (TX) / GP45 (RX) |

- 初めの依頼は A・B とも CS0 と CS29 だったが、GP29 は QMI の CS1 を出せないピン（出せるのは GP0・8・19・47）なので
  外し、A は GP0 だけにした（同じ日のユーザー決定）。
- PSRAM は初期化して ID と書き読みを確かめ、使えなければ SRAM だけで続ける（`board` に理由を出す）。
- フラッシュ 16MB = ファーム 8MB + S: 8MB（FAT12、4KB x 2,045 クラスタ、FAT は 1 つ）。
- GP2〜GP43 と PIO0〜2 はファームが使わない（A は GP2〜GP25・GP28・GP29）。プログラムから使う口はまだ無い。

### 使い方

端末は 921600 baud・8N1・VT100 系（Tera Term、minicom、picocom など）。

- 起動が終わるとシェルになる。**Ctrl-[** でデバッグログへ、**Ctrl-]** でシェルへ（ユーザー指示）。ログは端末の代替画面に
  出すので、戻るとシェルの画面が残っている。ログの間は Space（か s）で止める・続ける、c で消す、q・Ctrl-C でも戻る。
  シェルの出力はその間捨てずに待つ。
- Ctrl-[ は端末から ESC キーと同じ 1 バイトで届くので、**ESC キーでもログへ移る**。矢印キーなどの列（ESC に続けて字が届く）は
  シェルへ渡す。見分けは「ESC のあと 50ms 何も来なければ単独」。ESC を単独で使うプログラムには、いまは ESC が届かない。
- シェルの中から見るなら `dmesg`（`-f` でログの表示へ、`-c` で消す）。
- 端末の大きさは起動のときに尋ねる。窓の大きさを変えたら `resize`。
- sgcore だけのコマンド: `board` `clock` `psram` `ps` `mem [-v]` `fsck` `dmesg` `resize` `setdate` `reboot` `bootsel`。

### クロックと電圧（ユーザー指示。sgcore だけの設定）

既定は定格の **150MHz・1.10V**。`S:/SystemSettings/sgcore.cfg` の `clock =`（MHz）と `voltage =`（V、1.10〜1.30 の
0.05 刻み）で変える。起動のとき 1 回だけ読む。`clock 302.4 1.30` と打てば書き込み、`clock default` で定格に戻す。

- PLL でぴったり作れないクロックと、範囲の外の値は断る（ファイルに直に書いたときは定格で起動する）。
- 定格以外で起動したときはウォッチドッグ（8 秒）を掛け、5 秒動けば良しとする。**起動できなければ自動で再起動し、
  その回は定格で動く**（シェルの初めに知らせる）。設定は書き替えないので、`clock` で直すまでは次の起動でまた試す。
- 5 秒を過ぎてからの不安定は見つけない。
- フラッシュと PSRAM は 100.8MHz を越えない分周を選ぶ（150MHz なら 1/2 = 75MHz、302.4MHz なら 1/3）。PSRAM の読み取りの
  遅れ（RXDELAY）は起動のたびに通る範囲を探して真ん中を使う。

### PSRAM の CS の選び方（ユーザー指示）

同じ `sgcore.cfg` の `psram =` に `gp0`・`gp47`・`none`（A は `gp0`・`none`）。`psram gp0` と打てば書き込み、次の起動から効く。
行が無ければ UF2 の名前の CS。B の 2 つの UF2 の違いは、この既定だけ。

- 動かすのは選んだピンだけ。もう 1 つのピンには別の回路がつながっているかもしれないので、自動では探しに行かない。
- 答えない・読み書きが合わない・設定が読めないときは、PSRAM なしで続け、理由をシェルの初めと `board`・`psram` に出す。
- 初期化の途中や起動から 5 秒以内に止まったら、ウォッチドッグで再起動し、その回は PSRAM なしで動く（クロックも定格以外
  だったときは、先にクロックだけを定格に戻す）。設定は書き替えないので、次の起動ではまた試す。

### 作りの要点

- **フラッシュを書く間**は、もう 1 つのコアを doorbell の割り込み（SRAM）で待たせる。合図は RTOS のコア間の呼び出しと
  同じ割り込みの別の番号で、`flash.c` が受けて振り分ける（`MB_IPI_EXTERNAL`）。
- コンソールの受け取りは DMA の環（8KB）。消去の 45ms の間に届いた字も落とさない。
- `sh_term.c`（テキスト面の端末）の代わりの `term.c` は、字をそのまま流し、カーソルの位置だけを数えて相対の移動に直す。
- 止まったとき（HardFault など）は、直前のログと理由を UART に出して再起動する。

### 確かめ

`scripts/test_sgcore_hw.py /dev/ttyACMn`（SRAM だけの版は `--no-psram`）。シェル・ファイル・行の編集・表示の切り替え・
書き込み中の打鍵・再起動をまたぐ保存の 32 項目。S:/sgtest だけを使い、終わったら消す。実機（RP2350B、CS GP47）の結果:

| 条件 | 結果 |
|---|---|
| 150MHz・1.10V、PSRAM あり | 全項目 |
| 302.4MHz・1.30V、PSRAM あり | 全項目 |
| SRAM だけ（`SGCORE_NO_PSRAM=ON`、302.4MHz のとき） | 全項目、空き 183KB |
| CS GP0 の版を GP47 の基板へ（PSRAM が見つからない場合） | SRAM だけで起動 |
| `psram gp0`（この基板には無い） | PSRAM なしで起動。`gp47` に戻すと 8MB |
| PSRAM の初期化でわざと止めた版（`-DSGCORE_TEST_DEFS=SGCORE_TEST_PSRAM_HANG`） | 約 8 秒で自動で再起動し、PSRAM なしで起動 |
| 400MHz・1.10V（起動できない設定） | 自動で 150MHz に戻って起動 |

**RP2350A の版は組めることだけを確かめた**（基板が無い）。CS GP0 に PSRAM がある B の基板でも未確認。

### 同じ日に直したシェルの不具合

`src/shell/sh_mem.c` の確保が毎回先頭から空きを探し、8,192 行の `sort -u` が 18.7 秒かかっていた（302.4MHz）。いちばん前の
空きの位置を覚えて 6〜7 秒に。配る番地は前と同じ（乱数 120 万回の確保・解放・伸長で一致）。本体のシェルにも効く。

### まだ無いもの

SGX のプログラム・言語（mruby・MicroPython・SG BASIC）・書庫・USB のストレージ・時刻の保存・GPIO / PIO の口・`../mculink`。
該当するコマンドは `help` に出さない。計画は `TODO.txt`。

## 2026-12-20 シェルの HardFault 修正・転送仕上げ・可変ファーム枠と 3 言語サイズ計測

### 1. シェルの HardFault 修正（`src/shell/sh_main.c`）

- **現象**: 実機で `echo [zq]`（一致しないワイルドカード）のあとに `ls -lR S:/` を打つと、`sh_free` で 100% HardFault。
- **原因**: `-mfloat-abi=softfp` でリンクされる newlib の `setjmp`/`longjmp` が `{r4..fp, ip, lr}` しか保存せず、
  Cortex-M33 の FPU callee-saved レジスタ `s16〜s31`（GCC が整数変数のスピル先に使う）を保存・復元しないため、
  `longjmp` で呼び元 `sgsh_builtin_main` の変数が破壊されていた。
- **対処**: ARM VFP 環境向けに `sh_jmp_buf`（104 B）・`sh_setjmp`・`sh_longjmp`（`stmia`/`vstmia {s16-s31}`）を
  `src/shell/sh_main.c` に実装し、`sh_run_line`・`sh_run_text`・`sh_source` で使用（本体ファームにも効く）。
- **確かめ**: ホスト `scripts/test_sh.py` 74 scenes / 0 NG、実機（`/dev/ttyACM1`）で `echo [zq]` → `ls -lR S:/` の連続実行が
  HardFault せず通ることを確認。

### 2. シリアル転送（ZMODEM）と `psram_div` の仕上げ

- `psram_div` の残り条件を実機で確認:
  - 302.4 MHz / 1.30 V で `1/2`（151.2 MHz）はタイミング合わず自動で `1/3`（100.8 MHz）へ復帰。
  - 100.0 MHz / 1.10 V で `1/1`（100.0 MHz）は動作（`rx 1 (1-2), errors 0`）。
- 転送試験: ホスト `scripts/test_zmodem.py` 全 11 項目 OK、実機 `scripts/test_sgcore_zm.py` は PSRAM あり **21 OK / 0 NG**、
  SRAM 単体（`psram none`）でも **21 OK / 0 NG**（700 KB 含む 6 本の往復・`rz`/`sz`・中断復帰・容量超過拒否）。
- `src/filer/zmodem.c` の変更に合わせて `src/filer/fchrome.h` の `FILER_REV_MINOR` を 186 → 187 に更新。

### 3. 3 言語の有無 8 パターンの実測サイズ

ファーム領域サイズを決める前に、`sgcore-rp2350b-cs47` へ 3 言語（SG BASIC・MicroPython・mruby、画面・音・シートの口は除く）を
一時リンクして実サイズを計測した:

| 構成 | `.bin` (B) | `.bin` (KB) | `bss` (B) | `.uf2` (KB) |
|---|---:|---:|---:|---:|
| 言語なし | 253,144 | 247.2 | 84,308 | 495.0 |
| SG BASIC のみ | 446,120 | 435.7 | 84,856 | 872.0 |
| MicroPython のみ | 494,088 | 482.5 | 85,280 | 966.0 |
| mruby のみ | 1,465,496 | 1,431.1 | 84,628 | 2,863.0 |
| SG BASIC + MicroPython | 678,496 | 662.6 | 85,828 | 1,326.0 |
| SG BASIC + mruby | 1,647,848 | 1,609.2 | 85,176 | 3,219.0 |
| MicroPython + mruby | 1,700,416 | 1,660.6 | 85,728 | 3,322.0 |
| 3 言語すべて | 1,882,584 | 1,838.5 | 86,276 | 3,677.5 |

### 4. 可変ファーム枠（0.5〜4 MB、0.5 MB 刻み）と残り全部 S:（動的フラッシュ容量検出）

- **ユーザー決定**: α4 では 3 言語すべてを載せ、対象フラッシュは 4 MB と 16 MB（RP2354 2 MB は後回し、言語の選択バリエーションは α5）。
  ファーム枠は 0.5 MB〜4 MB を 0.5 MB 刻み（`SGCORE_FW_KB`、既定 **2048 = 2 MB**）とし、**残りが 256 KB を切ったら 512 KB 足す**。
- **実装**:
  - `sgcore/flash.c`: 起動時に JEDEC ID（`0x9F`）からフラッシュ総容量を検出（`flash_detect_size`）。
  - `src/storage/sysdisk.{h,c}`: `SGNANO_SYSDISK_DYNAMIC` を追加し、ファーム直後からフラッシュ末尾までを S:（FAT12、最大 4,084 クラスタ）にする。
    2,728 クラスタ超では FAT を 2 ブロック（16 セクタ = 8 KB）に自動拡張（本体の 4 MB 固定レイアウトは不変）。
    `ro_fat` 静的配列を廃止して 384 B（256 クラスタ単位）のスタック読みへ変更（本体ファームの空き SRAM も +2,044 B 改善）。
  - `sgcore/check_size.cmake`: `SGCORE_FW_BYTES` 超過でビルド失敗。`board` に `flash 16 MB (firmware 2.0 MB, S: 14.0 MB)` を表示。
- **確かめ**:
  - ホスト `scripts/test_sysdisk.py`: 本体 4 MB OK、動的 14 MB（FAT 2 ブロック・3,580 クラスタ）OK。
  - 実機（16 MB フラッシュ、2 MB ファーム + 14 MB S:、`sgcore-rp2350b-cs47`）: `board` 正常、自動フォーマット（3,580 クラスタ）、
    `test_sgcore_hw.py` **32 OK / 0 NG**、`test_sgcore_zm.py` **21 OK / 0 NG**。
  - 3 種 UF2（`a0` / `b0` / `b47`）および本体ファーム `ninja -C build` ビルド通過。
  - 未確認: 4 MB フラッシュ基板・RP2350A 基板・CS GP0 PSRAM 基板での実機動作。

### 5. SGX プログラムの実行（`sgcore/sgx_run.c`、ABI 5.49）

- **実装**:
  - `sgcore/sgx_run.c` にヘッドレス・SMP 対応の SGX ローダーとランタイムを実装（`sgx_spawn_program`・`sgx_spawn_builtin`・`sgx_spawn_image`・`sgx_prog_*`）。
  - PSRAM あり時はキャッシュ窓（`0x11...`）、PSRAM なし時は SRAM へ自動配置して再配置・実行する。
  - `src/sgx/sgx_fmt.c`・`sgx_strtod.c`・`sgx_heap_fw.c` を共通利用し、`double_funcs`（`sgx_dfuncs.inc` + `sgx_cfuncs.inc`）・IPC（`src/ipc/ipc.c`）・ファイル・タスク・同期（`mutex`/`sem`/`queue`）を接続。
  - `src/sgx/sgx_heap_fw.c` の `sgx_on_core0()` は `SGNANO_SGCORE` では常に `false` とし、SMP で Core 0 に載った SGX タスクでも `malloc`（ヒープ拡張）が動くようにした。
  - `sgx_run.c` 内のタスク離脱（`exit`/`task_exit`）にも `s16〜s31` 保存版の自前 `sgx_setjmp`/`sgx_longjmp` を使用。
  - ファームサイズ: `300,096 B`（約 293 KB、2 MB 枠に対して残 1,755 KB）。
- **実機確認（2 枚目基板 RP2350B 16 MB、CS GP47）**:
  - **PSRAM あり**: `argecho.sgx`（`argv[0]` パス付与確認）・`df.sgx`・`cksum.sgx`・`awk.sgx`（パイプ入力＋倍精度 DCP `sqrt`＋`sgx_fmt_vsnprintf`）・`argecho.sgx | cksum.sgx`（SGX→SGX パイプ）が全通過、終了後メモリリーク 0。
  - **セルフコンパイル**: `sgcc.sgx`（897 KB）で `hi.c` をコンパイルして `hi.sgx`（1,180 B）を生成し、そのまま実行して `sgcc on sgcore: sum=5050` を確認。
  - **マルチコア並列（`c0test.sgx`）**: クラッシュせず完走し、タスク生成・セマフォ・`task_join`・`task_exit`・DCP 倍精度一致（`fdiff=0.00e+00 ddiff=0.00e+00`）・デュアルコア SRAM 並列計算 **1.55x** を確認（非対称コア固定の 4 項目は SMP 仕様差による NG）。
  - **SRAM 単体（`psram none`）**: `hi.sgx`・`df.sgx`・`awk.sgx`・`argecho.sgx | cksum.sgx` がすべて動作することを確認。
  - 試しの `S:/sgxtest` は削除し、`fsck` 0 problems・`psram gp47` 復帰を確認。

### 6. 3 言語（SG BASIC・MicroPython・mruby）の組み込みと 2.5 MB ファーム枠化

- **実装**:
  - `sgcore/rbterm_headless.c`: MicroPython・mruby・SGX が共通で使う SMP セーフなヘッドレス端末層（タスクごとの sink テーブル・capture buffer・シリアル出力）。
  - `sgcore/mem.c`: `vmem_block_size()`・`pmem_block_size()` を追加。
  - `sgcore/lang_stubs.c`: 画面・ローレゾ・GFX・音・MIDI・ADC・ユーザー GPIO/PIO（Step 5 で実体化予定）・ネットのヘッドレス非対応スタブを一括提供。
  - **SG BASIC**: `sgcore/CMakeLists.txt` に `sgbasic_fw`（flex/bison）を組み込み、`sgbasic`・`sgbc` を有効化。
  - **MicroPython**: `sgcore/py_run.c` にヘッドレス SMP ランナー（最大 4 インスタンス並行、PSRAM キャッシュ窓・SRAM 単体の両対応）を実装し、`build_micropython/rp2350/libmicropython.a`・mbedTLS SHA1/SHA256（`hashlib`）・FFT（`sgx_fft.c` + `src/dsp/fft_*`）をリンク。
  - **mruby**: `sgcore/rb_run.c` にヘッドレス SMP ランナー（最大 4 インスタンス並行、VFP `s16-s31` 保存版の自前 `rb_setjmp`/`rb_longjmp`、割り込みではなく M33BEATOS タスクから `rb_vm_tick()` を呼ぶフラッシュ安全な `rb_tick`）を実装。`src/ruby/mrb/rbcore_mrb.c` に `SGNANO_SGCORE` 用のキャッシュ窓/SRAM 素通しガードと `rb_core_init_lock()` を追加。`build_mruby/out/rp2350/lib/libmruby.a` とヘッドレス対象 `src/ruby/mrb/*`（fb/bitmap/lowres/gfx/sound/sheet/socket を除く）をリンクし、`mruby`・`mirb`・`mrbc` を有効化。
  - **ファーム枠の拡張（ユーザー規則適用）**: 3 言語＋SGX 統合後の `.bin` が **`1,918,076 B`（1,873.1 KB）** となり 2 MB 枠に対する残りが 174.9 KB（256 KB 未満）となったため、規則どおり `SGCORE_FW_KB` の既定を `2048` → **`2560`（2.5 MB 枠、残 686.9 KB）** へ引き上げた（16 MB フラッシュでは S: = 13.5 MB、4 MB フラッシュでは S: = 1.5 MB）。
  - `scripts/sgcore_tools/fl2.sh`: 1.9 MB 書き込みが 22 秒タイムアウトに当たるのを解消するため 90 秒へ延長。
- **実機確認（2 枚目基板 RP2350B 16 MB、CS GP47）**:
  - `board`: `flash 16 MB (firmware 2.5 MB, S: 13.5 MB)`。
  - **SG BASIC**: `sgbasic S:/t.bas`（`sum= 5050  sqrt= 71.06335`）・`sgbc` → `sgbasic S:/t.sgb`・`sgbasic -e 'PRINT "inline", 6*7'` 通過。
  - **MicroPython**: `micropython -c`（`math`・`hashlib` SHA256・`os.getcwd()` → `5050 7.746 a67ca9aaaf132583 S:/`）・パイプ入力（`echo "hello sgcore" | micropython ...` → `HELLO SGCORE`）通過。
  - **mruby**: `mruby -e`（`(1..100).sum`・`Math.sqrt(60)`・`RUBY_VERSION` → `5050 / 7.746 / 4.0`）・パイプ入力（`HELLO RUBY`）・`Task.new { sleep 0.05; puts :task_ok }; t.join`（`task_ok`）・`mrbc` + `mruby -b`（`42`）通過。
  - **複数言語パイプライン**: `echo basic | micropython ... | mruby ...` → `basic+py+rb` 通過。
  - 実行後の `mem` でメモリリーク 0（`SRAM 2 blocks / PSRAM 1 blocks`）、`fsck` 0 problems（`13784 KB free`）。
  - 回帰試験: `test_sgcore_hw.py` **32 OK / 0 NG**、`test_sgcore_zm.py` **21 OK / 0 NG**、本体ファーム `ninja -C build` 通過（`SRAM_FREE_BYTES=195081`）。
  - 未確認: 3 言語それぞれの SRAM 単体（`psram none`）動作・4 MB フラッシュ基板・RP2350A・CS GP0 PSRAM 基板。

### 7. 3 言語の SRAM 単体（`psram none`）検証と、シェル・ジョブ管理の SMP 対応・3 言語並列試験

- **3 言語の SRAM 単体（`psram none`）検証と最適化**:
  - `src/basic/src/main.c`: `sgbasic_main` のスタック上にあった `cmdline`（64 KB）と `VM vm`（約 32 KB）の計 96 KB を `malloc` へ移動し、スタック消費を数百バイトへ削減。
  - `sgcore/main.c`・`src/shell/sh_main.c`・`sgcore/sgx_run.c`: SRAM 単体時のシェルスタックを 32 KB、シェルヒープ上限を 96 KB、組み込み SGX のスタック上限を 32 KB とし、空き SRAM を `155 KB` → **`246 KB`** へ拡大。
  - `sgcore/rb_run.c`・`src/ruby/mrb/rbcore_mrb.c`: SRAM 単体時の mruby 初期ヒープ 192 KB / スタック 16 KB / 拡張チャンク 8 KB / `prelude` 前 `mrb_full_gc()` を導入。
  - **実機確認（`psram none`、空き SRAM 246 KB）**:
    - **SG BASIC**: `sgbasic -e 'PRINT "basic-sram", 6*7, SQR(60)'` → `basic-sram 42 7.745967`（0.001 SEC）通過。
    - **MicroPython**: `micropython -c`（`math`・`hashlib` SHA256）→ `py-sram 5050 7.746 3f488ffe` 通過。
    - **mruby**: PSRAM あり時の起動直後実使用ヒープが **`332,748 B`（325 KB / 確保 448 KB）** であり、内蔵 SRAM 残り 246 KB に物理的に収まらないため `prelude: #<ScriptError: codegen error>` で安全に失敗（クラッシュ・リーク 0）。mruby は PSRAM 必須。
- **シェル・ジョブ管理の SMP 対応**:
  - `sgcore/api.c`: `sgcore_api` に不足していた `.task_create` / `.task_exit`（ファイル間の並列ストリーミングパイプで必須）を SMP 対応で実装し、`a_alloc` / `a_free` も `mb_mutex` 保護化。
  - `sgcore/console.c`・`sgcore/rb_run.c`: 前景ジョブ実行中（`rb_shell_is_child_busy()`）にシリアルからの `Ctrl-C`（`0x03`）と `Ctrl-Z`（`0x1A`）を `rb_shell_post_stop()` / `rb_shell_post_susp()` へ配送。
  - `src/shell/sh_mem.c`: `SGNANO_SGCORE` で `sh_alloc` / `sh_free` / `sh_realloc` を `mb_mutex` 保護化。
- **SMP 並列・ジョブ管理の実機確認（2 枚目基板 RP2350B 16 MB、CS GP47）**:
  - **3 言語同時バックグラウンド実行**: `sgbasic S:/b.bas & micropython S:/p.py & mruby S:/r.rb &` → `jobs` / `ps` / `wait` で 3 本すべて正確に完走（`1250025000`）。
  - **同一言語 2 本同時 SMP 並列実行**: MicroPython ×2・mruby ×2・SG BASIC ×2（`0.729 SEC` / `0.908 SEC`）すべて完走。
  - **ファイル間ストリーミングパイプ（`SA->task_create` 経路）**: `S:/p1.py | S:/p2.rb` → `PIPE 100 5050` 通過。
  - **ジョブ制御**: 前景 mruby / MicroPython 無限ループの `Ctrl-C` 停止（MicroPython は `KeyboardInterrupt`）、前景 mruby の `Ctrl-Z` サスペンド（`[17] Suspended`）→ `jobs` → `kill %` → `wait`（`[17] Ended`・`no jobs`）通過。
  - 試しファイル全削除後、`fsck` 0 problems・ログエラー 0。

### 8. GPIO（GP2〜GP43）と PIO0〜PIO2 の開放（ABI 5.50、3 言語＋SGX）

- **実装**:
  - `sdk/sgx/include/sgx_api.h`・`src/gpio/userio.h`: ABI **5.50** として `pio_available_mask()`・`pio_select(pio_idx)`・`pio_set_gpio_base(pio_idx, base)` の 3 関数を追加（後方互換: 既定は PIO2）。
  - `sgcore/userio_sgcore.c`: SMP セーフ（`mb_mutex` 保護）な `GP2..GP43` GPIO 開放（UART0 GP44/45・PSRAM CS・GP0/1 は保護）と、PIO0・PIO1・PIO2 全 3 基（計 12 SM）の独立所有管理・タスク/プログラム終了時の自動解放を実装。
  - `sgcore/sgx_run.c`・`py_run.c`・`rb_run.c`: `.gpio_*`・`.pio2_*`・`.pio_*` を接続し、終了時に `userio_pio2_release()` で自動片づけ。
  - **3 言語結合**: mruby（`Machine::PIO2.available_mask / select / set_gpio_base`）、MicroPython（`machine.PIO2.available_mask / select / set_gpio_base`、`libmicropython.a` 再ビルド）、SG BASIC（`MACHINE.PIO2MASK / PIO2SELECT / PIO2GPIOBASE`）。
- **実機確認（2 枚目基板 RP2350B 16 MB、CS GP47）**:
  - **MicroPython**: GP20 出力→読み戻し（`True` / `False`）、GP44・GP47 保護（`-11`）、`available_mask() == 7`、PIO0/1/2 全 3 基の命令ロード＆FIFO ループバック（`0x11111111` / `0x22222222` / `0x33333333`）通過。
  - **mruby**: GP21 出力→読み戻し（`true` / `false`）、GP44 保護（`-11`）、`available_mask == 7`、PIO0/1/2 全 3 基の FIFO ループバック（`10000000` / `10000001` / `10000002`）通過。
  - **SG BASIC**: `MACHINE.PIO2MASK()` → `7`、`PIO2SELECT(0..2)` → `0, 1, 2`、`GPIOINIT(22)` → `0`、`GPIOINIT(44)` → `-11` 通過。

## 2026-12-20 MCULINK ライブラリ ABI 5.51 と 3 言語結合

- `../mculink`（MIT ライセンス）のコア 4 本（`ml_crc32.c` / `ml_ring.c` / `ml_frame.c` / `ml_link.c`）と RP2350 ポート 2 本（`ml_port_rp2_pio.c` / `ml_port_rp2_native.c`）を `sgcore` へ組み込み、ABI **5.51** として 9 関数（`mculink_open` / `mculink_close` / `mculink_poll` / `mculink_send` / `mculink_recv` / `mculink_state` / `mculink_mtu` / `mculink_tx_space` / `mculink_stats`）を `sgx_api_t` 末尾へ追加した（本流 `sgnano` は `-SGX_ENOTSUP` スタブ）。
- `sgcore/mculink_sgcore.c`: 最大 4 ハンドルを `mb_mutex` で SMP 保護。転送方式は `LOOPBACK`（自己・対向ペア）、`RP2_PIO`（SPI X1..X16 / DVP8 + DMA）、`RP2_SPI`（ネイティブ SPI X1 + DMA）の 3 種。オプションの GPIO フロー制御ピン対応。全ピンを `userio_pin_ok()` で保護検査し、GP0/1・GP44〜47・UART・PSRAM CS は `-SGX_EACCES`（`-3`）で拒否。動的バッファは `pmem_alloc` / `pmem_free` を使用（当初 `pico_malloc` を使い 2 ハンドル目で OOM パニックしたため修正）。SGX・MicroPython・mruby の終了時に `userio_mculink_release()` で自動解放する。
- 3 言語結合:
  - **mruby**: `Machine::MCULink`（`open` / `close` / `poll` / `send` / `recv` / `state` / `mtu` / `tx_space` / `stats`・定数一式）。
  - **MicroPython**: `machine.MCULink`（キーワード引数 `open(**kw)`・全メソッド・定数一式、`libmicropython.a` 再ビルド）。
  - **SG BASIC**: `MACHINE.MLOPEN` / `MLCLOSE` / `MLPOLL` / `MLSEND` / `MLRECV$` / `MLSTATE` / `MLMTU` / `MLSPACE` / `MLSTATS`。
- バイナリサイズ: `sgcore-rp2350b-cs47.bin = 1,951,052 B`（2.5 MB 枠内の残り **654.7 KB** ≥ 256 KB のため 2.5 MB 維持）。
- ボード 2（RP2350B 16 MB、CS GP47）での実機確認:
  - **MicroPython**: 自己ループバック `PY_SELF 0 2 512 11 b'hello-py-ml' 1 0 0`、対向ペア `PY_PAIR 2 2 b'A2B-123' b'B2A-456' 0 0`、`RP2_PIO`・`RP2_SPI` open/poll/close 成功、保護ピン GP44 拒否（`-3`）。
  - **mruby**: `RB_SELF 0 2 512 11 hello-rb-ml 1 0 0`、`RB_PAIR 2 2 RB-A2B RB-B2A 0 0`、`RB_HW 0 1 0 -3`。
  - **SG BASIC**: `BAS_SELF 0 2 512 12 hello-bas-ml 1 0 0`、`BAS_PAIR 2 2 BAS-PING 0 0`（0.021 秒）。
  - 試験後の `fsck`: `0 problems`、`mem`: `SRAM 297 KB free / 2 blocks`、`PSRAM 6143 KB free / 1 blocks`（リークなし）。
  - 未確認: 外部ジャンパ結線した RP2 PIO / ネイティブ SPI による物理ワイヤ送受信（ボード 2 は無結線のため初期化・状態遷移・ピン保護・解放まで確認）。

## 2026-12-20 既存シェル向け SGX アプリの SMP 動作試験とスレッドセーフ化監査

- `build/sgx/` からヘッドレス実行可能な既存 SGX アプリ 51 本をボード 2 の `S:/_smp` へ ZMODEM 転送し、単体・5 段パイプライン・並列 SMP 実行を検証した。
  - 単体通過: `awk`・`sed`・`grep`・`diff`・`find`・`df`・`cksum`・`cmp`・`cut`・`expr`・`head`・`tail`・`sort`・`uniq`・`wc`・`tr`・`od`（`-x`）・`paste`・`fold`・`expand`・`unexpand`・`uuencode`・`uudecode`・`basename`・`dirname`・`realpath`・`uname`・`id`・`date`・`ps`・`mem`・`iconv`（UTF-8↔Shift_JIS 往復）・`make`・`bat -p`・`sgcc -S`・`sgas`・`fiotest`（19/19 PASS）・`ipctest`（IPCTEST SELF OK）・`ffttest`（FFT: all ok）。
  - `ipcabuse`: 82/83 通過（残り 1 件は AMP 前提で「Core 0 の IPC が ENOTSUP になる」ことを期待する検査であり、SMP の `sgcore` では両コアとも RTOS タスクのため Core 0 の IPC が正常動作する仕様通り）。`stress.sgx` は画面モード 3 を要求する描画系テストのためヘッドレスでは想定通り終了。
  - 並列 SMP 実行: 5 段 SGX パイプライン（`grep | sed | awk | sort | uniq`）、3 本同時バックグラウンド実行（`cksum & wc & iconv & wait`）、`sgcc -S` + `micropython` + `mruby` 同時並列実行がいずれも正常完了。
- SMP 監査と修正:
  1. `sgcore/sgx_run.c`: ABI 表の `.fft` / `.fft_real` が未接続（NULL）で `ffttest.sgx` が `pc=00000000` で停止したため接続。
  2. `src/dsp/fft_work.c`: `SGNANO_SGCORE` では `pmem_alloc()` がすでにキャッシュ窓（`PSRAM_CACHED_BASE`）を返すのに `PSRAM_NOCACHE_BASE` からの変換を行っていたため、`#ifdef SGNANO_SGCORE` でそのまま扱うよう修正。
  3. `sgcore/sgx_run.c`: `reap_tasks()` が子タスク終了直後に `t->used = false` を落として別コアの新規タスクへスロット再利用され得る競合を、`t->joined` フラグ導入（`a_task_join` かプログラム終了までスロット保持、スタックは `MB_T_DEAD` 時に即解放）で防止。
  4. `src/ruby/rbfs.c`（`op_mx` + `usb_lock`）・`src/ipc/ipc.c`（`ipc_port_lock`）・`src/ruby/rbfh.c`（`rb_vm_slot()` 分離）・`sgcore/py_run.c`（`mp_get_state_ctx()` 分離）・`sgcore/rbterm_headless.c`・`sgcore/console.c` の排他を確認。
- 回帰試験: ホスト `scripts/test_sh.py` **74/74 OK**、実機 `scripts/test_sgcore_hw.py` **32/32 OK**、`scripts/test_sgcore_zm.py` **21/21 OK**、`fsck` **0 problems**、メモリリークなし。

## 2026-12-20 残件 1-1〜1-5（書庫・USB MSC・時刻保存・TUI シリアル描画・本流 MCULINK）

- **1-1 書庫対応**: `miniz`（MIT）・`bzip2`（BSD）・`LZMA SDK`（PD）および `src/archive/*` を `sgcore` へ組み込み、`sgcore/api.c` と `sgcore/sgx_run.c` に `.arc_*` を配線（`SGX_ARC_ZIP`/`SGX_ARC_7Z` と `ARC_KIND_ZIP`/`ARC_KIND_7Z` の番号変換と、`S:` 上での `7z` 作成時 256 KB メモリバッファ下限を修正）。`src/archive/arcfw.c` を `SGNANO_SGCORE` のキャッシュ窓対応にした。
- **1-2 USB MSC ストレージ対応**: `sgcore/tusb_config.h`（TinyUSB ホスト MSC + ハブ）を追加し、`sgcore/shim/tusb.h` を廃止。`usbmsc.c` / `msc512.c` / `usbpart.c` / `fscore.c` / `exfat.c` / `ntfs.c` を組み込み、`sgcore/disk.c` で `tuh_task()`・パーティション走査・動的ドライブ割り当て（`A:`〜`Z:`、`S:` 併存）を実装。
- **1-3 時刻（RTC）の `S:` 保存・復元**: `src/app/rtcsave.c` を組み込み、`main.c` で起動時復元（`rtcsave_boot`）・`shell_task` で初回ファイル作成（`rtcsave_create_work`）、`disk_task` で定期・手動保存（`rtcsave_app_time`）を実行。
- **1-4 Curses / TUI アプリのシリアル端末対応**: `sgcore/sgx_run.c` に ANSI エスケープ出力による `text_clear` / `text_put` / `text_puts` と `mouse` / `pad` / `ime_*` スタブを実装し、`btop.sgx`・`vdiff.sgx`・`more.sgx`・`less.sgx` がシリアル端末上で描画・`'q'` 終了できることを確認。
- **1-5 本流 `sgnano` 側の MCULINK（ABI 5.51）本実装**: `sgcore/mculink_sgcore.c` を共通ドライバ `src/gpio/mculink_fw.c` へ統合し、`CMakeLists.txt`（本流）と `sgcore/CMakeLists.txt` の両方でビルド。`userio_pio_available_mask()`（本流は PIO2 のみ、`sgcore` は PIO0〜2）と `userio_pin_ok()` で各基板の制約を自動適用。
- バイナリサイズ: `sgcore-rp2350b-cs47.bin = 2,173,708 B`（2.5 MB 枠内の残り **437.2 KB** ≥ 256 KB のため 2.5 MB 維持）。
- ボード 2 実機確認（**17 OK, 0 NG**）:
  - 書庫: `gzip/gunzip`・`bzip2/bunzip2`・`xz/unxz`・`tar -czf/-tzf`・`zip/unzip -l`・`7z a/7z l`・MicroPython `machine.Archive`・mruby `Machine::Archive` 全通過。
  - USB MSC: `disk` タスク + TinyUSB ホスト常駐動作を確認（外部 USB メモリ接続での読み書き実機試験は未確認）。
  - 時刻保存: `setdate 2026-12-20 17:05:00` → `TIMEIDX.DAT` / `TIME1.DAT` / `TIME2.DAT` 生成 → `reboot` → `clock restored from S:`（2026 年復元）を確認。
  - TUI: `more.sgx`・`btop.sgx`・`vdiff.sgx`・`less.sgx` の描画・終了を確認。`fsck` **0 problems**。

## 2026-12-20 USB ハブ経由 MSC 実機試験（FAT / exFAT / NTFS 2 並列・3 並列読み書き）

- ボード 2 に USB ハブ経由で USB メモリ（`Kingmax USB2.0 FlashDisk`, 1904 MB, `A:` FAT）と USB-HDD（`152D:0578`, 76319 MB, `B:`/`C:`/`F:` FAT, `D:` exFAT, `E:` NTFS）の計 6 パーティション＋`S:` を接続して実機検証。
- 試験中に発見・修正した不具合 3 件:
  1. `sgcore/disk.c`: `scan_drives_locked()` が 10 ms ごとに `drv_n = 0` で表を書き直す最中に別コアの `filer_drive_lookup()` が `No such drive` を見る SMP 競合 → 一時配列＋`spin_lock` による原子的更新へ修正。
  2. `sgcore/CMakeLists.txt` / `src/input/usbmsc.c`: `sgcore` が未パッチの TinyUSB 0.18.0 を参照していたため本流と同じ `~/tinyusb-master` へ切り替え、あわせて `tuh_msc_umount_cb` で転送中だった `msc512` を `msc512_abort()` するよう修正。
  3. `sgcore/disk.c`: `disk_task()` で exFAT / NTFS の状態機械を進める `fs_poll()` の呼び出しが抜けており、`D:`/`E:` がタイムアウトしていたため追加。
- 2 並列・3 並列 SMP MSC 読み書きストレス試験（MicroPython×2 + mruby、全バイト一致＋SHA-256 照合、**7 OK / 0 NG**）:
  1. **2 並列（異デバイス: `A:` FAT + `D:` exFAT、各 5×32 KB）**: 6.9 秒、全一致（5/5・5/5）。
  2. **3 並列（異 FS 同時: `A:` FAT + `D:` exFAT + `E:` NTFS、各 5×16 KB）**: 10.2 秒、全一致（5/5・5/5・5/5）。
  3. **3 並列（同一 exFAT `D:`、3 タスク×4×16 KB）**: 10.2 秒、全一致（4/4×3）。
  4. **3 並列（同一 NTFS `E:`、3 タスク×4×16 KB）**: 10.6 秒、全一致（4/4×3）。
  5. **3 並列（同一 FAT `A:`、3 タスク×4×16 KB）**: 12.7 秒、全一致（4/4×3）。
  - 全一時フォルダ削除後、`S:` の `fsck` **0 problems**、`mem` 正常（SRAM 274 KB free / PSRAM 4091 KB free）。

## 2026-12-20 シリアル端末連携・シェル/TUI 改善とメモリ最適化

- **`sgnano_remote` シリアルコンソール統合プロトタイプ（別リポジトリ `../sgnano_remote`）**:
  - メインウィンドウ全体を `QTabWidget`（ファイラー / シリアルコンソール）へ載せ替え、同一ポート接続時の自動切断ハンドオフを実装。
  - VT220 基準の端末エミュレータ（`TerminalBuffer`）と `EmbFont16`（8×16 / 16×16 等倍描画、`TerminalWidget`）、ウィンドウサイズ追従、実機 `sh_term.c`/`text.c` 準拠のパレット・全アトリビュート（太字・下線・上線・取消線・左右線・4 辺枠・点滅・反転・非表示・回転・倍角）、`Ctrl-[` ボタン、Tab フォーカス移動抑止、切断/終了時のフォアグラウンドアプリ停止（`\x1d\x03` 送出・バックグラウンド残存）を実装。CTest **4/4 合格**。
- **`sgcore` / `sgsh` / `sgx_curses` / TUI アプリ改修**:
  - `sgcore/sgx_run.c`: `a_text_put()` で全 `SGX_T_*` アトリビュート送出・差分出力化・罫線幅 1 セル修正・縦倍角下半分保護（`tp_dh` 80×256）・`a_text_cols()`/`a_text_rows()` での DSR ライブサイズ再取得・終了時の `\x1b[0m\x1b[0 e\x1b[100;100 B\r\n` リセットを追加。
  - `sgcore/rbterm_headless.c`: 直接シリアル出力時の `capture_feed()` を廃止し、`df` 等 SGX コマンドの 2 重出力を解消。
  - `src/shell/sh_main.c`: `sh_complete_commands()` で `PATH` 配下の `.sgx` コマンドも Tab 補完、`dir` → `ls !*` エイリアス追加、単文字 `<英字>:` を csh ラベルから除外してドライブ切替（`A:`/`S:` 等）を実装。
  - `sdk/sgx/sgx_curses.c`: 最大画面を `240×80`（動的確保）へ拡張、`A_SG_DW` 横倍角の 2 倍セル幅進みを修正。
  - `apps/btop/btop.c`: SMP 両コア（Core 0 / Core 1）の `idle` 稼働率から両コア負荷を算出し、画面サイズに合わせて 2 本の履歴グラフ・全パネルを動的拡張。
  - `apps/bat/bat.c`: 既定のページングを `PAGING_NEVER` へ変更（ページングは `| less` または `--paging=always`）。
- **メモリ最適化（`sgcore`）**:
  - `sgsh` ヒープ（`SH_HEAP_MAX`）と exFAT/NTFS キャッシュ（`FS_CACHE_BLOCKS_MAX`）を各 **512 KB** に調整。
  - `third_party/bzip2` の `BZ2_rNums` (2,048 B)・`BZ2_crc32Table` (1,024 B) を `const` 化してフラッシュへ移動。
  - `sgcore/CMakeLists.txt` で `memmap_sgcore.ld` を生成し、`libm` の複素数関数群（`lib_a-c*.o`）と `libgcc` の `_muldc3.o`/`_divdc3.o`（計約 7.6 KB）をフラッシュへ配置。
- **検証結果**:
  - ホスト試験: `scripts/test_sh.py`（**74 scenes, 0 NG**）、`scripts/test_curses.py`（**62 OK, 0 NG**）。
  - ボード 2 実機（`build_sgcore/b47/sgcore-rp2350b-cs47.elf`）:
    - 起動直後 `mem -v`: **SRAM 360 KB total / 291 KB free**（+14 KB）、**PSRAM 8,192 KB total / 7,678 KB free**（`shell` 512 KB + `partitions` 1.5 KB）。
    - `df`（exFAT/NTFS マウント）後 `mem -v`: **PSRAM 7,084 KB free**（最大連続 7,018 KB、`fs cache` 512 KB、変更前 4,087 KB から **+2,997 KB**）。
    - `S:/bin`（70 本）・`S:/sbin`（3 本）を ZMODEM 転送、`A:`/`S:` ドライブ切替、`cursesdemo`・`btop`・`less`・`bat`・`df`・`dir` の動作を確認。
  - 未確認: `sgnano_remote` の Windows クロスビルド（`build-windows`）再ビルドは未確認。

## 2026-12-20 α4 RC1 リリースエンジニアリング（発生した問題と対処）

`alpha4-2026.12-rc1` のリリースエンジニアリングで検出した問題と対処を 1 件ずつ記録する。

1. **`docs/sgx_abi.md` の版・仕様ずれ（ABI 5.47 → 5.51）**:
   - 現象: 冒頭が ABI 5.47 のままで、ABI 5.50（複数 PIO 選択・GPIOBASE 設定）および ABI 5.51（MCULINK リンク層）の本文節が欠落していた。`docs/machine_api.md` も同様に未記載。
   - 対処: `sdk/sgx/include/sgx_api.h` および 3 言語バインディングの実コードと突き合わせて `docs/sgx_abi.md`（§5.58 / §5.59）と `docs/machine_api.md` を更新し、`docs/sgx_abi.pdf` を再生成。
2. **`docs/sgcore_manual.md` の UART・GPIO・設定キー記述誤り**:
   - 現象: UART0 を GP0/1 と誤記し、設定キーを `clock_mhz` と誤記していた。
   - 対処: `sgcore/CMakeLists.txt`・`sgcore/userio_sgcore.c`・`sgcore/clock.c` と照合し、UART ピン（RP2350A: UART1 GP26/27、RP2350B: UART0 GP44/45）・開放 GPIO 範囲・設定キー（`clock` / `voltage` / `psram` / `psram_div`）を訂正して PDF を再生成。
3. **`sgcore` の PSRAM CS ピン別ファーム分割を廃止（緊急対応・ユーザー指示）**:
   - 現象: `a0`/`b0`/`b47` の 3 バイナリに分かれており、配布・運用が煩雑だった。
   - 対処: `sgcore/CMakeLists.txt`・`scripts/build_sgcore.sh` を **RP2350A (`sgcore-rp2350a.uf2`) / RP2350B (`sgcore-rp2350b.uf2`) の 2 種類** へ統合。初回既定は `psram = none`（安全に SRAM 起動）とし、`S:/SystemSettings/sgcore.cfg` または `psram` コマンドで `gp0`/`gp8`/`gp19`/`gp47`（B のみ）/`none` を切替可能にした。
4. **`sgcore` のキオスク自動起動（`Startup.cfg`）と `reboot` 異常判定の誤認**:
   - 現象: `sgcore` に `S:/SystemSettings/Startup.cfg` 自動起動が無かった。また、当初 `watchdog_hw->reason & WATCHDOG_REASON_TIMER_BITS` で異常再起動を判定しようとしたが、`c_reboot` の `watchdog_reboot()` と誤認する恐れがあった。
   - 対処: `src/shell/sh_main.c` に `-c` 実行を追加し、`sgcore/main.c` の `run_startup_cfg()` で `Startup.cfg` を 1 回自動実行するように実装。異常再起動判定は `watchdog_enable_caused_reboot()` と `stop_and_restart()` 専用の `watchdog_hw->scratch[2]` クラッシュ印の併用に修正。
5. **`apps/bat/bat.c` の `files` 配列メモリリーク（`test_btop_bat` 8 件 NG）**:
   - 現象: ホスト全件試験 `scripts/test_all.sh` で `test_btop_bat` の `bat` 全 8 項目が失敗（2026-12-19 の `files[32]` → `malloc` 化時に `free(files)` が抜けており、ASan/LSan がリークで非 0 終了していた）。
   - 対処: `bat_main_impl()` の全 return 経路に `free(files)` を追加。修正後 `python3 scripts/test_btop_bat.py` が **17 OK, 0 NG** で通過。
6. **`sgcore` の `c_reboot` 後 `Startup.cfg` 誤スキップ＆ランナーエイリアス問題**:
   - 現象: (a) `c_reboot()` が `watchdog_reboot(0, 0, 10)` を呼ぶと次起動で `watchdog_enable_caused_reboot()` が `true` となり `Startup.cfg` がスキップされた。(b) `Startup.cfg` の `.py` ランナーにエイリアス `python` を使っていたため `sgsh -c` で終了コード 2 になった。
   - 対処: `c_reboot()` で `watchdog_hw->scratch[2] = SGCORE_REBOOT_MAGIC` を設定して異常再起動（`SGCORE_CRASH_MAGIC` / WDT タイムアウト）と厳密に区別し、ランナーを実体名（`micropython` / `sgbasic` / `mruby`）へ変更。ボード 2 実機で `reboot` 後に `KIOSK_OK:kiosk,rc1` の自動起動を確認。
7. **SRAM 単体モード（`psram none`）の `child_io_new()` OOM とシェルヒープ最適化**:
   - 現象: `psram none` + `reboot` の SRAM 単体モードで、`src/shell/sh_child.c` の `child_io_new()` が子プロセス 1 本あたり 40 KB（`stdout` 32 KB + `stderr` 8 KB）をシェルヒープ（当時 96 KB）から要求するため、3 言語・`grep.sgx`・`reboot` まで `out of memory` になった。
   - 対処: `child_io_new()` に **4 KB + 1 KB 自動フォールバック** を実装（`scripts/test_sh.py` 74 scenes, 0 NG）。さらに `sgcore/rb_run.c` に mruby SRAM ヒープの段階フォールバック（192 KB → 160 KB → 144 KB）を追加し、SRAM 単体時のシェルヒープ上限（`src/shell/sh_main.c`）を実機で比較検証した：
     - **96 KB**: 空き 226 KB / 最大連続 142 KB → Python・SG BASIC・外部 SGX 動作 OK、mruby は確保失敗。
     - **48 KB**: 空き 274 KB / 最大連続 190 KB → Python・SG BASIC・外部 SGX・`psram gp47` 復帰 OK、mruby は 160 KB フォールバックで VM 起動するも `prelude` で `codegen error`（192 KB まで 2 KB 不足）。
     - **36 KB**: 空き 286 KB / 最大連続 202 KB → シェル自身の初期消費で残りが 5 KB を切り `sgsh: out of memory`。
     - **44 KB（採用）＋`partitions` 事前確保（`sgcore/main.c`）**: 起動直後に `usbpart_poll(false)` で `partitions`（1,568 B）を高番地端へ寄せて分断を完全解消し、空き **278 KB / 最大連続 278 KB（284,928 B・分断ゼロ）** を達成。**Python・SG BASIC・外部 SGX・`psram` 双方向切替・`reboot`・`fsck` すべて正常動作**。一方 `mruby` は 256 KB ヒープを確保しても `rbfile_mrb_prelude` のコンパイルピークで `codegen error` となった。**【2026-12-21 ユーザー決定】SRAM 単体での `mruby` 動作は事前コンパイル済みバイトコード（`.mrb`）のみに制限する**（`prelude` の `irep` 事前コンパイルは `TODO.txt` へ積んだ）。
8. **POSIX IPC × マルチインスタンス意地悪複合ストレステスト（2 台実機結果）**:
   - **ボード 2（`sgcore` PSRAM 8 MB・SMP）**: `scripts/test_sgcore_ipc_torture.py` **9/11 PASS**（T1: Py×3 + Rb×2 + Bas×2 の **7 並列競合 1300/1300 完全一致**、T2a/T2b: 5 段ネストロック保持クラッシュ復帰 + EPERM、T3: unlink 済みゾンビ SHM 世代分離、T5: 32 枠枯渇＆断片化再利用 `LEFT=0`、T7: **256 KB SHM 4 並列 SMP 非キャッシュ一貫性**、T8: `ipcs` 空・リーク `dSRAM=0 KB / dPSRAM=3 KB`・`fsck 0 problems`）。
   - **ボード 1（本流 `sgnano` RC1）**: `scripts/test_sgnano_ipc_torture.py` **7/10 PASS**（T1 7 並列 1300/1300・T2a/T2b・T3・T5・T8a/T8b `SYSFSCK bad=0` PASS。FB 2.4 MB 常駐時は T4 の 6 本目・T7 の 4 本目の Ruby インスタンスが PSRAM 上限で安全に拒否される限界を確認）。
   - 未確認・残り: `test_sgcore_release.py` の `cursesdemo` 自動出力判定の微調整、ボード 1 の `test_launch.py` / `stress_sgx.sh`、および最終配布前の `-dirty` 除去ビルド（`REMINDERS.txt` 整理または worktree ビルド）。


## 2026-12-21 α4 本番テスト・履歴ヒープ修正・mruby プレリュード事前コンパイル化

`alpha4-2026.12-rc1` を GitHub pre-release 公開（`990104c`）した後、α4 正式版へ向けた本番テストで以下を検出・修正・実証した。

1. **SRAM 単体モードでのシェル履歴 OOM（`src/shell/sh_edit.c`）**:
   - 現象: (a) `reboot` / `bootsel` 時の `sh_flush_history()` → `hist_save()` が `sbuf_t` の倍増再確保で `sh_oom()` を呼び、再起動自体を中断していた。(b) 200 行近い履歴ファイル `S:/SystemSettings/.sgsh_history` を 44 KB の SRAM 単体シェルヒープへ `hist_load()` すると残りが 5 KB を切り、`job_new_lang` → `child_io_new` が `sgsh: out of memory` で失敗していた。
   - 対処: `hist_save()` を必要バイト数事前計算＋`sh_alloc()`（不足時は古い行から段階トリム、`sh_oom()` を絶対に呼ばない）へ変更。また `sh_mem_total_bytes() < 128 KB` のときは `hist_add()` の保持上限を 24 行に抑え、`hist_load()` は空きヒープの半分を超える履歴ファイルを読み飛ばすように修正。ホスト `scripts/test_sh.py` **74 scenes, 0 NG**、実機で `psram none` ⇔ `psram gp47` + `reboot` の正常動作を確認。
2. **mruby プレリュードの事前コンパイル（`mrbc -B` → `mrb_load_irep`）と SRAM 単体 mruby 実証**:
   - 実装: `rbfile_mrb_prelude`（`src/ruby/mrb/rbfile_prelude.rb` → `rbfile_prelude_irep.h`、8,667 B）および本流向け `socket_prelude`（`src/ruby/mrb/rbsocket_prelude.rb` → `rbsocket_prelude_irep.h`、355 B）をホスト `mrbc -B`（`scripts/gen_mrb_preludes.sh`）で事前コンパイルし、`rbcore_mrb.c`・`rbsocket_mrb.c`・`scripts/host_mruby/main.c` で `mrb_load_irep()` 読み込みへ変更。さらに `sgcore/rb_run.c` の `RB_HEAP_INIT_SRAM` を `224 KB` → `160 KB`（フォールバック 144/128/112 KB）へ調整し、ファイル I/O 用に SRAM 約 102 KB を残す構成とした。
   - ホスト試験: `scripts/test_mruby.py` **23/23 全件 OK**（`fs_compat.rb` 74/74 行 CRuby 一致含む）。
   - ビルド: `sgcore-rp2350a.elf`・`sgcore-rp2350b.elf`・`sgnano.elf`（`SRAM_FREE_BYTES=167168`、`sramfn OK`）すべて成功。
   - **ボード 2 実機 SRAM 単体モード（`psram none`、空き 278 KB 連続）の結果**:
     - **事前コンパイル済み `.mrb`（`File.write`/`File.read`/`File.delete` 込み）**: `MRB_SRAM_OK sum=5050 arr=20,40,60 io=hello_sram` — **PASS**。
     - **インライン `-e` ソース実行**: `mruby -e "puts 'RB_EVAL_OK ' + (1..100).sum.to_s"` → `RB_EVAL_OK 5050` — **PASS**（小規模ソースならオンボードコンパイルも動作）。
     - **`.rb` ソースファイル＋`File.write`**: オンボードコンパイルで追加ヒープを消費するため `File.write` 時に `Errno::ENOMEM`（ファイル書込みを伴う用途は事前コンパイル `.mrb` または PSRAM を使用）。
     - `psram gp47` + `reboot` 復帰後: `SRAM 291 KB free` / `PSRAM 7678 KB free` / `fsck 0 problems`。
3. **ボード 1（本流 `sgnano`）本番テスト結果**:
   - `scripts/stress_sgx.sh`: **PASS**（60,763 ms / 59.1 fps / max_clean 103 / 54 rounds / 6,912 KB R/W / errors 0 / verify_ng 0）。
   - `scripts/test_device.py`: **20 pass, 0 fail, 0 skip**。
   - `scripts/test_launch.py`: **`RESULT 134/134 START`**（SGX 50 + Ruby 32 + Python 27 + BASIC 25、アプリ実リーク 0）。
   - `A:/bin` 実機起動: `sgcc.sgx`・`sgas.sgx`・`make.sgx`・`iconv.sgx -l` すべて OK、`SYSFSCK bad=0`。
4. **`rbfs.c` `list_alloc()` の段階フォールバック（96 KB → 24 KB → 12 KB）とボード 3（RP2350A・8 MB フラッシュ・PSRAM なし）実機検証**:
   - 現象: `src/ruby/rbfs.c` の `list_alloc()` が `stat` / `File.open` / `File.write` のたびに 96 KB（1,024 件 / 64 KB）を一括確保していたため、SRAM 単体モードで `.rb` ソースをオンボードコンパイルした直後の `File.write` が `Errno::ENOMEM` になっていた。
   - 対処: `list_alloc()` に 96 KB → 24 KB（256 件 / 16 KB）→ 12 KB（128 件 / 8 KB）の段階フォールバックを追加。ホスト `scripts/test_mruby.py` **23/23 全件 OK**、`sgcore-rp2350a.elf`・`sgcore-rp2350b.elf`・`sgnano.elf` すべてビルド OK。
   - **ボード 3（RP2350A rev 3、8 MB QSPI フラッシュ `0x174020`、PSRAM なし、UART1 GP26/GP27）実機検証結果**:
     - `board`: `RP2350A rev 3, 2 cores at 150.0 MHz`, `flash 8 MB (firmware 2.5 MB, S: 5.5 MB)`, `PSRAM none`, `free pins GP2-GP25, GP28, GP29, PIO0, PIO1, PIO2`。
     - `mem -v`: **SRAM 360 KB total / 278 KB free / 278 KB largest（284,928 B 連続）**。
     - **mruby `.rb` ソース＋`File.write` / `File.read` / `File.delete`**: `MRB_RP2350A_OK sum=5050 arr=20,40,60 io=rp2350a_sram` — **PASS**（SRAM 単体で `.rb` ソース実行＋ファイル I/O まで完走）。
     - **mruby `-e` インライン実行**: `RB_EVAL_A_OK 5050` — **PASS**。
     - **SG BASIC**: `12345` — **PASS**。
     - **MicroPython**: `S:` ファイル書き出し・`Startup.cfg` キオスク自動起動（`KIOSK_A_OK`） — **PASS**。
     - **PSRAM 未搭載基板での安全フォールバック（`psram gp0` + `reboot`）**: `[psram] id 00 00 00` → `CS GP0: no PSRAM answered; running from SRAM only` — **PASS**（ハングせず安全に SRAM 単体へフォールバック）。
     - 最終 `fsck`: `S: 5 files, 5 folders, 5580 KB free, 0 problems`。

5. **言語無し版 `sgcore-nolang`（RP2350A / RP2350B の 2 種類、ファーム枠 1 MB）の新設と実機テスト**:
   - 実装: `sgcore/CMakeLists.txt` に `SGCORE_NO_LANGS=ON` オプション（既定ファーム枠 `SGCORE_FW_KB=1024` = **1 MB**）と `sgcore/nolang_stubs.c` を追加、`scripts/build_sgcore.sh` で `a` / `b` / `a-nolang` / `b-nolang` の 4 種をビルド可能にした。
   - サイズ: `sgcore-nolang-rp2350a.elf` / `sgcore-nolang-rp2350b.elf` とも **`text 577,596 B`（564 KB、1 MB 枠に対し余裕 471 KB）**、`bss 123,556 B`（3 言語版より −11 KB）、UF2 `1,143,808 B`。RP2354（内蔵 2 MB フラッシュ）でも `S:` を 1 MB 確保できる。
   - **ボード 3（RP2350A rev 3、8 MB フラッシュ、PSRAM なし）での SGX ベース実機テスト結果**:
     - 起動・メモリ: `flash 8 MB (firmware 1.0 MB, S: 7.0 MB)`、**SRAM 379 KB total / 297 KB free / 297 KB largest（304,512 B 連続、3 言語版比 +19 KB）**。
     - **ZMODEM (`rz`/`sz`)**: 外部 SGX アプリ 8 本（`hello`/`cat`/`grep`/`sort`/`wc`/`awk`/`bat`/`df`）を `S:/bin/` へ一括転送 **8/8 PASS（rc=0）**。
     - **SGX 実行・パイプライン・並列**: `hello.sgx` PASS、`df.sgx`（`S:/ 7,156 KB`）PASS、4 段パイプライン `cat | grep apple | sort | wc -l`（`2`）PASS、`awk.sgx`（`AWK_SUM=65`）PASS、`bat.sgx` 非ページャ出力 PASS、バックグラウンド実行 `hello.sgx & ; wait` PASS。
     - **言語無効化の確認**: `micropython` / `mruby` / `sgbasic` すべてクラッシュせず安全なエラーメッセージで終了（PASS）。
     - **キオスク自動起動**: `Startup.cfg` で `S:/bin/hello.sgx` を指定し `reboot` 後の自動実行を確認（PASS）。
     - **書庫圧縮（SRAM 単体限界）**: `zip`/`7z`/`gzip`/`bzip2`/`xz` の圧縮は 297 KB SRAM 単体では `not enough memory` で安全拒否（圧縮作業には PSRAM 推奨）。
     - **リーク・整合性**: 全試験後 `mem -v` **297 KB → 297 KB（`dSRAM = 0 KB`）**、`fsck` **`0 problems`**。
   - 未確認: `sgcore-nolang-rp2350b.elf` のボード 2（PSRAM 8 MB + USB MSC）での実機検証。

6. **ボード 2（`sgcore` RP2350B + PSRAM 8 MB + USB MSC）での `sgcc` / `sgas` / `make` / `iconv` / 全 5 CPU 実機検証**:
   - `B:/bin/` へ ZMODEM（`scripts/zm.py put --remote-dir B:/bin`）で `make.sgx`・`iconv.sgx`・`sgas.sgx`・`sgcc.sgx`（計 1.15 MB）を 15.4 秒（73.4 KB/s）で転送。
   - **ネイティブ Cortex-M33（SGX）**:
     - `sgcc` `-O0` / `-O1` / `-Os` コンパイル＋実行（`malloc`/`double`/`printf`/`argc`/`argv`、`M33_OK sum=5050 d=3.14 arg=hello`）: 各 **2.3 秒・すべて PASS**。
     - 分割コンパイル `-c`＋リンク（`a.o` + `b.o` → `ab.sgx`、`LINK_OK 42`）: **PASS**。
     - `make.sgx` + `sgcc` 2 ファイルビルド＆実行（`MAKE_OK 123`）: **PASS**。
   - **クロス 4 CPU コンパイル＋`cpuguess`＋`S:/bin/comrun.sgx` 実機実行（すべて `CPU_OK <cpu> 5050`）**:
     - **x86 (`--target=x86`)**: **2.6 秒**、`cpuguess = x86` — **PASS**。
     - **6502 (`--target=6502`)**: **2.9 秒**、`cpuguess = 6502` — **PASS**。
     - **Z80 (`--target=z80`)**: **3.0 秒**、`cpuguess = z80` — **PASS**。
     - **68000 (`--target=68000`)**: **3.0 秒**、`cpuguess = 68000` — **PASS**。
   - **`sgas --target=x86`＋`S:/bin/comrun.sgx`**: `SGAS_X86_OK` — **PASS**。
   - **`iconv.sgx` UTF-8 ⇔ Shift_JIS 往復**: `cmp` 一致（`CMP=0`）＋`こんにちは世界` 確認 — **PASS**。
   - **気づき**: `sgcore` では組み込み `comrun_image_size == 0` のためシェル組み込み `comrun` 呼び出しが `No such device` となる（`S:/bin/comrun.sgx` を直接指定すれば全 4 CPU 正常動作）。
   - 後片付け後 `fsck`: `S: 79 files, 5 folders, 13192 KB free, 0 problems`。
