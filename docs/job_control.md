# SGNANO ジョブ管理 詳細仕様・内部動作・コマンド・ABI 解説

対象: sgnano α3 ファームウェア（SGX ABI 5.36、M33BEATOS、シェル `sgsh`） / 作成日: 2026-12-05

本書は、sgnano における**ジョブ管理の全体構造、シェル・RTOS・SGX ランタイムの内部動作、全ジョブ制御コマンドの仕様、および関連する SGX ABI・ファーム内部 API** を実装に基づいて解説するリファレンスです。

---

## 1. 全体像と階層アーキテクチャ

sgnano のジョブ管理は、シェル `sgsh` が提供する **OS/2 風の統一ジョブ制御**（`start` / `detach` / `fg` / `bg` / `suspend` / `resume` / `ends` / `&` / `Ctrl-Z`）を最上位に置き、その下で 3 言語（mruby / MicroPython / SG BASIC）・SGX バイナリ・スリープを統一的に扱う 4 層構成になっています。

```
+-------------------------------------------------------------------------+
| Layer 1: Shell (sgsh)  [src/shell/sh_child.c, sh_cmds.c, sh_main.c]     |
|   sh_jobs[8] unified job table, 2-stage stop, Ctrl-Z/fg/bg, FG key,     |
|   32KB/8KB stdout/stderr rings, screen ownership & dynamic FB release   |
+------------------+--------------------+-------------------+-------------+
                   |                    |                   |
        +----------+--------+  +--------+--------+  +-------+----------+
        | SGX / SG BASIC    |  | mruby child     |  | MicroPython      |
        | sgx.c             |  | rbrun.c         |  | pyrun.c          |
        | MAX_PROGS=8       |  | RB_CHILD_MAX=4  |  | PY_MAX_INST=4    |
        | MAX_TASKS=24      |  | prio=22         |  | child prio=22    |
        +----------+--------+  +--------+--------+  +-------+----------+
                   |                    |                   |
+------------------+--------------------+-------------------+-------------+
| Layer 3: OS / Execution Runtime                                         |
|   Core 1: M33BEATOS (mb_kernel.c) - 32 prios, POSIX signals, QMI gate   |
|   Core 0: c0task (c0task.c)       - up to 4 compute subtasks (ABI 5.19) |
+-------------------------------------------------------------------------+
| Layer 4: Hardware & Display                                             |
|   RP2350B (2x Cortex-M33 @ 302.4 MHz), 520KB SRAM, 8MB PSRAM,           |
|   Mode 2 dynamic FB (4 pages x 600KB), VGA scanline render on Core 0/1  |
+-------------------------------------------------------------------------+
```

### 1.1 同時実行スロット上限

各層で確保されている同時実行枠は以下のとおりです。シェル自体は SGX のスロット `0` として動作するため、シェルから起動できる SGX / SG BASIC サブタスクは最大 7 本（スロット `1..7`）です。

| 対象 | 定数名 | 上限 | 定義箇所 | 備考 |
|---|---|---|---|---|
| シェル統合ジョブ表 | `SH_JOBS_MAX` | 8 | `src/shell/sh_child.c:988` | 全種別（SGX / BASIC / Ruby / Python / Sleep）の合計 |
| SGX / SG BASIC プログラム | `MAX_PROGS` | 8 | `src/sgx/sgx.c:117` | slot 0 = シェル本体（入口）、slot 1..7 = サブタスク |
| SGX 総タスク数 | `MAX_TASKS` | 24 | `src/sgx/sgx.c:118` | 全プログラム合計（Core 1 + Core 0） |
| Core 0 サブタスク | `C0TASK_MAX` | 4 | `src/core0/c0task.h` | Core 0 上の計算専用サブタスク（ABI 5.19） |
| mruby サブタスク | `RB_CHILD_MAX` | 4 | `src/ruby/rbrun.c:342` | シェルから起動する複数 mruby VM |
| MicroPython インスタンス | `PY_MAX_INST` | 4 | `src/python/pyrun.c:60` | ファイラー直接起動とシェルサブタスクで共有 |
| ストリーミングパイプ | `PIPE_MAX` | 4 本 | `src/shell/sh_child.c:24` | 最大 5 段の `.py`/`.rb` 並列パイプライン（8 KB/本） |
| 同期オブジェクト総数 | `MAX_OBJS` | 256 | `src/sgx/sgx.c:122` | SGX セッション全体の mutex / sem / queue 合計 |

### 1.2 M33BEATOS 優先度マップ（現行値）

M33BEATOS の優先度は `0`（最上位）〜 `31`（アイドル専用 `MB_PRIO_IDLE`）の 32 段階です。シェル本体が優先度 `20`、シェルから起動したサブタスクが優先度 `22` に配置されているため、**`start /s`（一時停止起動）の直後にサブタスクへ CPU を奪われず確実に `MB_SIGSTOP` を送れる**構造になっています。

| 優先度 | タスク | 役割・備考 |
|---|---|---|
| `0` | `render` | Core 1 側の VGA ペア描画手伝い（最優先） |
| `2` | `prof` | RTOS プロファイラ集計 |
| `6` | `cdviz` | 音楽 CD スペクトログラム解析 |
| `8` | `sndseq` | 音源シーケンサー |
| `10` | `filer` / `lan` | ファイラー I/O 作業タスク / USB-LAN (ECM) |
| `12` | `uart` / `compact` | UART 遠隔コマンド / SRAM オンラインコンパクション |
| `14` | `usb` | TinyUSB ホストスタック |
| `16` | `app` | アプリ監督タスク（`rb_work` / `py_app_time` / `sgx_session_alive`） |
| `17` | `music` | 音楽合成（奇数段でアプリより低く言語より高い） |
| `18` | `music read` | 音楽ファイルの先読み |
| `20` | `ruby` / `python` / SGX `prio 0` | シェル `sgsh`・ファイラー起動アプリ・`api->spawn()`・`wavout`・`archive` |
| `22` | Ruby/Python サブタスク / SGX `prio 1` | シェル起動の SGX・SG BASIC・Ruby・Python サブタスク |
| `24` | SGX `prio 2` | SGX 内の低優先度スレッド（計算式 `20 + 2 * prio`、上限 `30`） |
| `26` | `sh pipe`（SGX `prio 3`） | シェルのストリーミングパイプ前段タスク |
| `30` | SGX `prio 5+` | SGX タスク優先度の下限 |
| `31` | `idle` | アイドル専用（`MB_PRIO_IDLE`） |

---

## 2. シェル（`sgsh`）ジョブ管理の内部動作

### 2.1 ジョブ表とデータ構造

シェルのジョブ管理は `src/shell/sh_child.c` の静的配列 `sh_jobs[SH_JOBS_MAX]`（最大 8 枠）と単調増加するジョブ番号カウンタ `sh_next_job_id`（1 始まり）で管理されます。

**起動モード `sh_launch_mode_t`**（`src/shell/sh_int.h:55-59`）は、`SH_LAUNCH_FG`（0: フォアグラウンド）、`SH_LAUNCH_BG`（1: バックグラウンド）、`SH_LAUNCH_SUSP`（2: 一時停止状態で起動）の 3 種です。`start`・`detach`・`&` がグローバル変数 `sh_next_launch_mode` にモードを設定し、`sh_lang_run()` / `sh_child_run()` / `c_sleep()` が読み取って即座に `SH_LAUNCH_FG` へ戻します。

**ジョブ種別 `sh_job_kind_t`** と **状態 `sh_job_state_t`**（`src/shell/sh_child.c:990-1002`）は次のとおりです。終了したジョブは回収関数 `job_reap()` によって即座に `JOB_FREE` へ戻されるため、`DONE` に相当する滞留状態はありません。

- 種別: `JOB_FREE` (0), `JOB_SLEEP` (`"Sleep"`), `JOB_SGX` (`"SGX"`), `JOB_BASIC` (`"BASIC"`), `JOB_RUBY` (`"Ruby"`), `JOB_PYTHON` (`"Python"`)
- 状態: `JOB_RUN` (`"Running"`), `JOB_SUSPENDED` (`"Suspended"`)

**ジョブ構造体 `sh_job_t`**（`src/shell/sh_child.c:1004-1028`）の全フィールドは以下のとおりです。

| フィールド | 型 | 役割 |
|---|---|---|
| `kind` | `sh_job_kind_t` | 種別（`JOB_FREE` なら空きスロット） |
| `state` | `sh_job_state_t` | `JOB_RUN` または `JOB_SUSPENDED` |
| `id` | `int` | ジョブ番号（1 始まり、`sh_next_job_id++`） |
| `text` | `char *` | 表示ラベル（ファイルパス、`mruby -e`、`sleep 5` 等） |
| `end_ms` / `rem_ms` | `uint32_t` | `JOB_SLEEP` 用の終了予定時刻 / サスペンド時の残り時間（ms） |
| `prog_id` | `int` | `JOB_SGX` / `JOB_BASIC` の SGX プログラム ID（`1..7`） |
| `inst_id` | `int` | `JOB_RUBY` / `JOB_PYTHON` のサブタスクのスロット ID（`0..3`） |
| `owns_screen` | `bool` | フォアグラウンド直描画 SGX なら `true`（シェルの端末描画を抑止） |
| `holds_fb` | `bool` | サスペンド時に FB を持つモード（2 / 3 / 4）だったか |
| `saved_mode` | `int` | サスペンド時に退避した画面モード |
| `cap` | `char *` | フォアグラウンド直描画 SGX 用の rbterm キャプチャ（64 KB） |
| `py_repl_sink` | `bool` | フォアグラウンド Python REPL のグローバル sink 復元フラグ |
| `c` | `child_io_t *` | 入出力リング（stdout 32 KB + stderr 8 KB + 1 行入力 512 B） |
| `tty` | `io_t` | バックグラウンド時の出力先（全 0 = シェル端末） |
| `stopping` | `bool` | 停止要求発行済みフラグ |
| `stop_ms` | `uint32_t` | 停止要求時刻（非 0 の ms、強制停止済みで 0） |
| `code` | `int` | 終了コード（`JOB_SLEEP` の `Ctrl-C`/`ends` 時は `130`） |

### 2.2 起動経路とパイプラインの分岐

コマンドやスクリプトを実行すると、次のルールで「統一ジョブ管理」に入るか「同期実行」になるかが決まります（`sh_child.c:635-663`）。

1. **統一ジョブ管理（`job_start_lang()`）へ入る条件**: `mode != SH_LAUNCH_FG`（`&` / `start /b` / `start /s` / `detach`）、または「標準出力が端末（`io_out_tty(io)`）かつ標準入力リダイレクト無し（`!io->in`）のフォアグラウンド起動」。
2. **同期実行（ジョブ表を使わない）になる条件**: リダイレクトやパイプライン内でのフォアグラウンド実行。直接 `run_python()` / `run_ruby()` / `run_basic()` / `run_sgx()` で同期的に走らせます。
3. **`&` バックグラウンド起動の制限**（`sh_main.c:1989-2061`）: 単一コマンド（パイプ・リダイレクト無し）かつ、対象がバックグラウンド対応組み込み（`sleep`, `run`, `mruby`/`ruby`, `micropython`/`python`/`python3`, `sgbasic`/`basic`, `sgcalc`, `tracker`）または実行可能ファイル（`.rb`/`.mrb`/`.py`/`.bas`/`.sgb`/`.sgx`）のときのみバックグラウンド起動します。それ以外の通常の組み込みコマンド等は警告を出してフォアグラウンド実行へフォールバックします。
4. **`start` / `detach` のエイリアス展開**（`sh_main.c:1916-1986`）: `sh_launch_argv()` は先頭語の `ruby` → `mruby`、`python`/`python3` → `micropython`、`basic` → `sgbasic` を一時展開して起動し、戻る前に元の `argv[0]` ポインタを復元します。
5. **パイプラインの 2 方式**（`sh_main.c:1631-1913`, `sh_child.c:734-982`）:
   - **ストリーミングパイプライン**: 2〜5 段（`PIPE_MAX + 1`）、全段にリダイレクト・`|&`・エイリアスが無く、全段が `.py` または `.rb` ファイル実行（`.mrb`/BASIC/SGX は対象外）のとき有効。前段を `SA->task_create(pipe_stage_main, ..., 16KB, prio=3)` で並列起動し、8 KB PSRAM リングパイプ（`sh_pipe_t`）で直結します。
   - **バッファリングパイプライン**: 上記以外（最大 16 段）。前段の出力を `sbuf_t` に全量溜めて次段へ渡す逐次実行です。

### 2.3 ジョブの状態遷移

```
  [start /b, detach, &]          [fg]
         +----------------> JOB_RUN (BG) <---------------+
         |                    |   ^                      |
         |        suspend/stop|   |bg/resume        Ctrl-Z (SIGSTOP)
         |                    v   |                      |
  [start /s]             JOB_SUSPENDED <--------+   JOB_RUN (FG)
         +------------------> |                 |        ^
                              | fg (SIGCONT)    +--------+
                              +--------------------> (job_wait_fg)
                                                         |
  Ctrl-C / ESC / ends -> stopping=true (grace 2000ms)    | normal exit
                      -> timeout/ends -9 -> SIGKILL      v
                                                    job_reap()
                                                         |
                                                         v
                                                     JOB_FREE
```

### 2.4 `Ctrl-Z`（サスペンド）と `fg` / `bg` の内部手順

フォアグラウンド待機ループ `job_wait_fg()`（`sh_child.c:1352-1396`）が `sh_susp()` を検出すると、以下の順でサスペンドを実行します。

1. `job_suspend_impl(j)` で下位ランタイムを停止します。
   - `JOB_SLEEP`: 残り時間 `rem_ms = end_ms - SA->ms()` を保存。
   - `JOB_SGX` / `JOB_BASIC`: `sgx_prog_suspend(prog_id)` が全タスクへ `MB_SIGSTOP`（Core 0 タスクには `c0task_suspend()`）を送出。
   - `JOB_RUBY` / `JOB_PYTHON`: `rb_child_suspend()` / `py_child_suspend()` が `mb_kill(&tcb, MB_SIGSTOP)` を送出。
2. 入出力をバックグラウンド用に切替（`j->c->in_eof = true; j->c->io = &j->tty;`）。
3. **画面モードと FB の退避**:
   - `j->saved_mode = SA->mode()` を記録し、モード 2 / 3 / 4 なら `j->holds_fb = true` に設定。
   - 前景直描画 SGX（`owns_screen == true`）なら `rbterm_capture_end()` を呼んでキャプチャ済みテキストを端末へ流し、`j->cap` を解放。
   - `shell_restore_screen(false)` を呼び、テキストモードへ戻します。このとき **`release_fb = false` なのでモード 2 FB は解放されず描画内容が保たれます**。
4. フォアグラウンド所有権（`py_child_set_fg(-1)` / `rb_child_set_fg(-1)` / `rb_shell_child_busy(false)`）を解除し、`"\n[%d] Suspended %s\n"` を表示してプロンプトへ戻ります。

`fg`（`sh_job_fg` → `job_wait_fg`、`sh_child.c:1290-1334`）では逆手順を行います。`JOB_SUSPENDED` なら `job_resume_impl(j)`（`MB_SIGCONT` / `c0task_resume`）で再開し、`j->c->io = io; j->c->in_eof = false;`、フォアグラウンド所有権を再設定した上で、退避していた `saved_mode`・`holds_fb`（`SA->set_fb_visible(true)`）・`py_repl_sink`（グローバル sink 再接続）・`owns_screen`（キャプチャ再開）を復元します。

### 2.5 2 段階停止シーケンス（協調停止 → 2 秒猶予 → 強制停止）

ジョブへの停止要求（フォアグラウンドでの `Ctrl-C` / `ESC`、または `ends` コマンド）は、データ破壊やミューテックス取り残しを防ぐため 2 段階で行われます。

1. **第 1 段階: 協調停止要求（`job_stop_impl(j, false)`, `sh_child.c:1147-1187`）**
   - `j->stopping = true`、`j->stop_ms = SA->ms() | 1u`、`j->c->stop = true` を設定。
   - サスペンド中のジョブは停止要求を受け取れるよう自動で再開（resume）されます。
   - 種別ごとの停止通知:
     - `JOB_SLEEP`: `rem_ms = 0`, `end_ms = SA->ms()`, `code = 130` で即終了。
     - `JOB_SGX` / `JOB_BASIC`: `sgx_prog_stop()`（`stop_req = true` → 各 ABI の `sgx_stop_point()` で安全終了）。
     - `JOB_RUBY`: `rb_child_stop()`（`stop_req = true` → スライス境界・`rb_stop_point()` で `longjmp`）。
     - `JOB_PYTHON`: `py_child_stop()`（`stop_req = true` + `py_sched_kbd_intr()` で `KeyboardInterrupt` を予約）。
2. **第 2 段階: 強制停止（`job_stop_impl(j, true)`, `sh_child.c:1397-1401, 1690-1694`）**
   - `job_wait_fg()` または `sh_bg_poll()` が `(SA->ms() - j->stop_ms) > 2000u`（2 秒超過）を検出するか、`ends -9` / `ends -f` が指定されると即座に実行されます。
   - `sgx_prog_force_stop()` / `rb_child_force_stop()` / `py_child_force_stop()` が対象タスクへ `mb_kill(&tcb, MB_SIGKILL)`（Core 0 タスクには `c0task_kill()`）を送出します。

### 2.6 キー配信経路とバックグラウンド出力リング

キーボード入力はファイラーのキーディスパッチから現在のフォアグラウンド対象へ届けられます。

```
USB/UART Key -> filer.c:7053
  |-- py_has_fg_target() == true --> py_key()
  |     |-- Ctrl-Z (0x1A) ---------> rb_shell_post_susp()
  |     |-- ESC / Ctrl-C (0x03) ---> py_sched_kbd_intr() + rb_shell_post_stop()
  |     +-- other keys ------------> PY.keys[64] ring (for Python REPL)
  +-- else -> view_key() -> rb_key() (rbrun.c:2430)
        |-- shell_child_busy == true:
        |     |-- Ctrl-C (0x03) -------------------> shell_child_stop = true
        |     |-- Ctrl-Z (0x1A) -------------------> shell_child_susp = true
        |     |-- ESC (!is_sgx or Shift held) -----> shell_child_stop = true
        |     +-- other keys ----------------------> R.keys[] ring
        +-- shell_child_busy == false -------------> R.keys[] ring (sgsh edit_line)
```

- **背景ジョブのキー横取り防止**: `py_key_target()` は `suspended == true` または `has_sink == true`（標準入力をシェルから受けるサブタスク）にはキーを直渡ししません。Ruby 側の `take_key()`（`rbrun.c:2576-2605`）も、呼び出し元が背景・パイプ段の Ruby のサブタスク（`has_sink && slot_idx != rb_fg_child`）であれば `-1` を返します。
- **バックグラウンド出力のフラッシュ**: バックグラウンドジョブの出力は `child_io_t` の 32 KB stdout / 8 KB stderr リングに蓄えられ、**行編集中（`edit_line` 中）には画面へ流しません**。プロンプト表示直前・コマンド実行直後・ジョブ制御コマンド（`jobs`, `fg`, `bg`, `suspend`, `ends`, `wait`）実行時に `sh_bg_poll()` がリングを吐き出し、終了済みジョブを回収して `[N] Done ...` / `[N] Exit K ...` を通知します。

### 2.7 画面所有権・動的 FB 解放と回収・終了処理

- **画面描画の排他 (`sh_draw_ok`, `sh_main.c:47-50`)**: `!sh_child_owns_screen && (!sh_child_busy || SA->mode() == SGX_MODE_TEXT)` が真のときのみシェルの端末描画（`term_flush`）を行います。
- **動的モード 2 FB の保持と解放**: `sh_jobs_hold_fb()` はジョブ表内に `holds_fb == true` のジョブが 1 つでも残っていれば `true` を返します。`shell_restore_screen(true)` やプロンプト直前の安全弁、および FB 保持ジョブの `job_reap()` 時に、`!sh_jobs_hold_fb()` かつテキストモードであれば `SA->fb_release()` を呼んで 2.4 MB の PSRAM（600 KB × 4 ページ）をシステムへ返却します。
- **回収 (`job_reap`, `sh_child.c:1220-1287`)**: 残り出力をすべて吐き出し、終了コードを取得（SGX/BASIC の `code > 128` は `1` に正規化、`mrbc` の場合は出力ファイルを書き出し）、下位スロットを解放（`sgx_prog_release` / `rb_child_release` / `py_child_release`）して `memset(j, 0, sizeof *j)` で `JOB_FREE` へ戻します。
- **シェル終了時クリーンアップ (`sh_bg_shutdown`, `sh_child.c:1839-1878`)**:
  1. 全ジョブへ協調停止要求（サスペンド中も再開して停止）→ 最大 2000 ms 待機。
  2. 残存ジョブへ強制停止（`MB_SIGKILL` / `c0task_kill`）→ 最大 1000 ms 待機。
  3. それでも残るスロットは強制的に下位スロットとメモリを解放して終了。

---

## 3. M33BEATOS（RTOS 層）と Core 0 実行基盤の内部動作

### 3.1 タスク状態と独立した一時停止フラグ

M33BEATOS（`src/rtos/m33beatos.h`, `mb_kernel.c`）のタスク状態 `t->state` は `MB_T_READY` (1)、`MB_T_BLOCKED` (2)、`MB_T_SLEEP` (3)、`MB_T_DEAD` (4) の 4 状態です。これとは独立して 1 バイトの **`t->suspended`** フラグを持ちます。`suspended == 1` のタスクは `MB_T_READY` に戻ってもレディキュー `ready[]` へ追加されないため、スリープ中やブロック中のタスクに対して一時停止を行っても、待ち状態と一時停止状態が矛盾しません。TCB（`mb_task_t`）自体は常に SRAM に配置する制約があります（QMI 空間にあると `MB_ERR_PARAM` で拒否）。

### 3.2 POSIX 風シグナル機構

M33BEATOS は 1〜31 の 31 本のシグナル（`MB_NSIG = 32`）を 32 bit ビットマスクで管理します。

| 番号 | 定数名 | 既定動作 | 捕捉・ブロック | 主な用途 |
|---|---|---|---|---|
| 1 | `MB_SIGHUP` | 終了 | 可 | 切断通知 |
| 2 | `MB_SIGINT` | 終了 | 可 | 割り込み停止（Ctrl-C 相当） |
| 3 | `MB_SIGQUIT` | 終了 | 可 | 終了要求 |
| 6 | `MB_SIGABRT` | 終了 | 可 | 異常終了 |
| 9 | `MB_SIGKILL` | 終了 | **不可** | 強制停止（2 秒猶予超過・`ends -9`） |
| 10 / 12 | `MB_SIGUSR1` / `MB_SIGUSR2` | 終了 | 可 | ユーザー定義シグナル |
| 13 / 14 | `MB_SIGPIPE` / `MB_SIGALRM` | 終了 | 可 | パイプ断 / アラーム |
| 15 | `MB_SIGTERM` | 終了 | 可 | 通常終了要求 |
| 17 | `MB_SIGCHLD` | 無視 | 可 | サブタスク終了通知 |
| 18 | `MB_SIGCONT` | 無視（＋即再開） | 可 | 一時停止解除（未処理の `MB_SIGSTOP` も消去） |
| 19 | `MB_SIGSTOP` | 一時停止 | **不可** | 一時停止（`Ctrl-Z`・`suspend`・`start /s`） |
| 23 / 28 | `MB_SIGURG` / `MB_SIGWINCH` | 無視 | 可 | 緊急 / 画面サイズ変更 |

**主な RTOS シグナル API**（`src/rtos/m33beatos.h:198-214`）:

```c
int mb_kill(mb_task_t *t, int sig);                    /* task / ISR safe */
int mb_signal(int sig, mb_sighandler_t h);             /* 1 handler fn per task */
int mb_sigprocmask(int how, uint32_t set, uint32_t *old);
uint32_t mb_sigpending(void);
int mb_sigwait(uint32_t set, int64_t timeout_us, int *sig);
int mb_pause(void);                                    /* returns MB_ERR_INTR */
int mb_task_suspend(mb_task_t *t);
int mb_task_resume(mb_task_t *t);
```

### 3.3 シグナル配信の内部仕組み（PendSV フレーム注入と `svc 1` 復帰）

別タスクや ISR から `mb_kill(t, sig)` が呼ばれると、次のように安全に配送されます。

1. **`mb_kill()` 側の即時処理**（`mb_kernel.c:1047-1095`）:
   - `MB_SIGCONT` なら `suspended` を 0 に戻し、`MB_T_READY` であれば即座に `ready_add` して再スケジュールを要求。同時に保留中の `MB_SIGSTOP` を `sig_pend` から消去します。
   - 対象が `mb_sigwait()` 待機中なら直接シグナル番号を渡して `MB_OK` で起こします。
   - 配送可能なシグナルなら `sig_pend |= bit` を立て、`MB_SIGKILL` の場合は `suspended` も解除します。さらに `sig_interrupt(t)` でブロック／スリープ待ちを解除し、待ち関数から **`MB_ERR_INTR (-7)`** を返させます（ミューテックス待ちだった場合は優先度貸し出しも再計算）。
2. **PendSV 時のフレーム注入**（`mb_kernel.c:1030-1036`, `mb_port_m33.c:56-79`）:
   - コンテキストスイッチ時に `mb_kernel_pick()` が次に走るタスク `next` を選ぶと `sig_check(next)` が走ります。
   - `next != &idle_task && !next->sig_active && sig_ready(next) && next->state == MB_T_READY` なら、`next->sig_active = 1` として `mb_port_sig_inject(next)` が `next->sp` の下に以下を積みます（スタック残量が `splim + 64B` 未満なら今回見送り）。

```
High addr  [ original task frame ... ]  <-- saved in keep[7]
           [ keep[8]: cop, dcp[0..5], orig_sp ]  <-- t->sig_ret
           [ HW exception frame (8 words, 8B aligned):
               pc = mb_sig_deliver, lr = mb_sig_trampoline | 1, xPSR ]
Low addr   [ SW saved regs (9 words): r4-r11=0, EXC_RETURN=0xFFFFFFFD ] <-- t->sp
```

3. **`mb_sig_deliver()` の安全規則**（`mb_kernel.c:1199-1254`）:
   - **ミューテックス保持中の遅延**: `MB_SIGSTOP` や終了シグナル（`MB_SIGKILL` 含む）は、対象タスクがミューテックスを保持している間（`t->owned != NULL`）は**実行を遅延**して戻ります。最後のミューテックスを `mb_mutex_unlock()` で解放した瞬間に `mb_sig_deliver()` が自動で再実行され、デッドロックを防ぎます。
   - **`MB_SIGSTOP` の原子的停止**: `sig_pend` クリアから `mb_task_suspend(t)` までを割り込み禁止（`irq_save`）のまま実行し、直後の `MB_SIGCONT` 取りこぼしを防ぎます。
   - **`MB_ERR_INTR` への備え**: ブロック関数（`mb_mutex_lock`, `mb_sem_take`, `mb_sleep_us` 等）はシグナル受信時に `MB_ERR_INTR` を返すため、ロック取得が必須の箇所では `mb_mutex_lock_always()`（`MB_ERR_INTR` を再試行するラッパ）を使用します。
4. **`svc 1` による復帰**（`mb_port_m33.S:111-147`, `mb_port_m33.c:81-96`）:
   - `mb_sig_deliver()` から戻ると `mb_sig_trampoline` が `svc 1` を実行し、`mb_port_sig_return_c()` が `t->sig_ret` から `cop`, `dcp[6]`, 元の `t->sp` を復元します。
   - 注入経路では `mb_sig_deliver()` 末尾ではなく **SVC 1 の復元処理内で `t->sig_active = 0`** に下ろすため、復帰途中のプリエンプションによる `t->sig_ret` の二重上書きを防いでいます。

### 3.4 `mb_task_suspend` / `resume` と QMI 関所・MPU 停止

- `mb_task_suspend(t)` は `t->owned || t->want`（ミューテックス保持中または待機中）のタスクに対して `MB_ERR_STATE` を返して拒否します。
- **QMI 関所（`t->qmi`）**: PSRAM を使う VGA のフレームバッファ取得（Core 0）と Core 1 タスクの QMI アクセスを安全に調停するため、スタックが QMI 空間（`0x10000000..0x1FFFFFFF`）にあるタスクには生成時に `qmi` の常時印（bit1）が付きます。関所閉鎖中（`mb_gate_close_isr()`）は `qmi == 0` のタスクのみが走れ、閉鎖中に QMI へ触れたタスクは MPU の MemManage 例外（`render_qg_fault_c`）で一時印（bit0）を付けられて `gate_q` で眠り、開門（`mb_gate_open_isr()`）後に命令を再実行します。

---

## 4. ジョブ管理コマンド完全リファレンス

### 4.1 ジョブ指定（`spec`）の解決規則

`fg` / `bg` / `resume` / `suspend` / `stop` / `ends` / `wait` の引数 `spec` は `job_find()`（`src/shell/sh_child.c:1640-1678`）で共通解釈されます。

| 指定形式 | 解釈 |
|---|---|
| 省略 / `""` / `%` / `%%` / `%+` | **カレントジョブ**。コマンドごとの優先状態（`bg`/`resume` は `Suspended` 優先、`suspend`/`stop` は `Running` 優先、`fg`/`ends`/`wait` は任意）に一致する中でジョブ番号 `id` が最大のもの。一致が無ければ全ジョブ中 `id` が最大のもの。 |
| `N` または `%N`（正の整数） | ジョブ番号 `id == N` のジョブ。 |
| `%-` や文字列プレフィックス | **未実装**（`invalid job id` エラーになります）。 |

共通エラー（終了ステータス `1`）: `<cmd>: no current job` / `<cmd>: invalid job spec '...'` / `<cmd>: invalid job id '...'` / `<cmd>: no such job [N]`

### 4.2 コマンド一覧と詳細仕様

| コマンド | 構文・オプション | 概要 | 終了コード |
|---|---|---|---|
| `jobs` | `jobs` | バックグラウンド／サスペンド中のジョブ一覧を表示 | 常に `0` |
| `start` | `start [/f, /b] [/s] cmd [args...]` | OS/2 風起動（前景 `/f`・背景 `/b`・停止起動 `/s`） | FG はサブタスクの終了コード、BG/SUSP 成功 `0`、エラー `1` |
| `detach` | `detach cmd [args...]` | OS/2 風バックグラウンド起動（`start /b` と同一） | 成功 `0`、エラー `1` |
| `cmd &` | `cmd [args...] &` | バックグラウンド起動（非対応コマンドは警告し前景実行） | BG 成功 `0`、前景フォールバック時はサブタスクの終了コード |
| `fg` | `fg [id / %id]` | ジョブをフォアグラウンドへ移し、停止中なら再開 | サブタスクの終了コード、再サスペンド `0`、エラー `1` |
| `bg` / `resume` | `bg [id / %id]` / `resume [id / %id]` | サスペンド中のジョブをバックグラウンドで再開 | 成功（既に実行中含む）`0`、エラー `1` |
| `suspend` / `stop` | `suspend [id / %id]` / `stop [id / %id]` | 実行中のバックグラウンドジョブを一時停止 | 成功（既に停止中含む）`0`、エラー `1` |
| `ends` | `ends [-9, -f, -force] id/%id ...` | ジョブを終了（複数指定可。`-9`/`-f` は即強制停止） | 全成功 `0`、1 件でも失敗または引数不足 `1` |
| `wait` | `wait [id / %id]` | 実行中バックグラウンドジョブの完了を待機 | 完了・Ctrl-C で `0`、停止中指定や不在で `1` |
| `sleep` | `sleep seconds` | 指定秒数スリープ（小数可、上限 `1800000` 秒≒20 日） | 正常 `0`、Ctrl-C/ends `130`、引数不足 `1` |
| `ps` | `ps` | 外部 SGX（`S:/sbin/ps`）。M33BEATOS 全タスクを表示 | 常に `0` |

**各コマンドの細部と出力形式**:

- **`jobs`**: 通常ジョブは `[%d] %-9s %-6s %s`（例: `[1] Running   Python demo.py`）、`sleep` は残り秒付き `[%d] %-9s %-6s %s (%lu.%lus left)`。0 件時は `no jobs`。
- **`start`**: オプションは大文字小文字を区別しません（`/f`, `/fg`, `-f` / `/b`, `/bg`, `-b` / `/s`, `/susp`, `/suspend`, `-s`）。`/s` を併用すると `/f`・`/b` より優先されて `SH_LAUNCH_SUSP` で起動します。
- **`ends`**: 旧名称 `kill` は廃止され `ends` に統一されています。通常停止後、最大 500 ms 完了を待って回収し `[N] Ended ...` を出します。500 ms で終わらない場合は `stopping = true` のまま残り、2 秒経過後に `sh_bg_poll()` が強制停止します。
- **`bg` / `resume`・`suspend` / `stop`**: それぞれ同一関数（`c_bg` / `c_suspend`）の別名です。エラーメッセージの接頭辞はそれぞれ `bg:` / `suspend:` になります。
- **`wait`**: 引数省略時は `JOB_RUN` のジョブのみを待ち、サスペンド中のジョブは待ちません。サスペンド中のジョブを明示指定すると `wait: job [N] is suspended (use fg or bg/resume first)` で終了コード `1` になります。待機中の `Ctrl-C` は待機を抜けるだけでジョブ自体は停止しません。
- **`ps`**: Core 1 と Core 0 の全タスクを、現在実行中印 (`*`)、コア (`C0`/`C1`)、状態 (`R ready`/`B blocked`/`S sleep`/`D dead`)、優先度 (`cur/base`)、スタック総量・未使用量 (B)、実行時間 (ms)、切替回数、タスク名（サスペンド中は末尾に `(suspended)`）で一覧表示します。

```
# Typical interactive job control session in sgsh
sgsh> start /b python worker.py
[1] worker.py &
sgsh> start /s ruby sim.rb
[2] Suspended sim.rb
sgsh> jobs
[1] Running   Python worker.py
[2] Suspended Ruby   sim.rb
sgsh> bg %2
[2] Running sim.rb &
sgsh> suspend 1
[1] Suspended worker.py
sgsh> fg %1
[1] worker.py
(Ctrl-Z)
[1] Suspended worker.py
sgsh> ends -9 %1 %2
[1] Ended worker.py
[2] Ended sim.rb
sgsh> ps
```

---

## 5. SGX ABI・ファーム内部 API リファレンス（ABI 5.36 基準）

ジョブ管理とマルチタスクに関連する API は、SGX アプリから関数テーブル経由で呼ぶ**公開 ABI**（`sdk/sgx/include/sgx_api.h`）と、シェル `sgsh` やアプリ監督が直接呼ぶ**ファーム内部 API**（`src/sgx/sgx.h`）に分かれます。

### 5.1 サブタスク（プログラム）の起動・監視・制御・共有（公開 ABI）

```c
/* ABI 1.0 */
int   (*spawn)(const char *path, int argc, const char *const *argv);
bool  (*program_alive)(int id);
int   (*program_wait)(int id, uint32_t timeout_us, int *exit_code);
void  (*program_stop)(int id);
int   (*program_id)(void);
bool  (*share_set)(const char *name, void *ptr);
void *(*share_get)(const char *name);
/* ABI 5.11 */
unsigned (*run_context)(void);
```

- **`spawn(path, argc, argv)`**: `.sgx` ファイルを PSRAM に読み込み、新しいプログラム（優先度 `SGX_PRIO(0) = 20`）として起動します。成功時はプログラム ID（`0..7`、サブタスクは `1..7`）を返します。エラー時は負のエラーコード（Core 0 からの呼び出しは `-SGX_ENOTSUP`、パス不正・形式不良・枠不足は `-SGX_EINVAL`、ディレクトリは `-SGX_EISDIR`、PSRAM 不足は `-SGX_ENOMEM`）。
- **`program_alive(id)`**: プログラムが生存中（`used && !done`）なら `true`。
- **`program_wait(id, timeout_us, exit_code)`**: 2 ms 刻みで `sgx_stop_point()` を確認しつつ終了を待ちます。`timeout_us = SGX_WAIT_FOREVER (0xFFFFFFFFu)` で無期限待ち。終了で `0`（`*exit_code` に終了コード格納）、時間切れ・範囲外で `-1`。
- **`program_stop(id)`**: 対象プログラムの `stop_req = true` を立てる協調停止要求です。
- **`program_id()`**: 自プログラムの ID（入口プログラム = `0`）。Core 0 サブタスクからも呼び出し可能です。
- **`share_set(name, ptr)` / `share_get(name)`**: セッション内のプログラム間でポインタを共有する名前付きスロット（最大 16 個、名前 1〜15 B、`ptr == NULL` で削除）。
- **`run_context()`（ABI 5.11）**: 自身の起動文脈を返します。`SGX_RUN_FILER (0)`、`SGX_RUN_SHELL (1)`、`SGX_RUN_PIPE (2)`、`SGX_RUN_CHILD (3)`、`SGX_RUN_POPUP (4)`。

### 5.2 終了・協調停止点・障害隔離（公開 ABI 1.0）

```c
void (*exit)(int code);
bool (*stop_requested)(void);
void (*sleep_us)(uint32_t us);
void (*yield)(void);
```

- **`exit(code)`**: `prog->code = code; prog->stop_req = true;` とし、Core 1 では `longjmp(t->jb, 2)`、Core 0 では `c0task_exit_self()` で即終了します（戻りません）。
- **`stop_requested()`**: システム停止要求または自プログラムの `stop_req` が立っていれば `true`。Core 0 サブタスクからも参照可能です。
- **`sleep_us(us)` / `yield()`**: `sleep_us()` は 20 ms（`STOP_SLICE_US`）刻みに分割して毎回 `sgx_stop_point()` を確認します。`yield()` は `sgx_stop_point()` 後に Core 1 では 1 ms スリープ、Core 0 では `c0task_yield()` を実行します。
- **協調停止点 `sgx_stop_point()`**: `sleep_us`、`yield`、`task_join`、`program_wait`、および同期プリミティブの待ち（20 ms 刻み）で自動的に呼ばれます。停止要求を検出すると Core 1 は `longjmp(t->jb, 1)`、Core 0 は `c0task_exit_self()` で安全に後始末へ移ります。
- **スタック溢れ（`STKOF`）等の障害隔離**: SGX タスクで UsageFault 等が発生した場合、RTOS の `mb_fault_resume_pc()` が `sgx_fault_exit` へ復帰先を差し替え、`code = 139`, `stop_req = true` を立てて当該プログラムのみを安全終了します。

### 5.3 タスク（スレッド）・Core 0 サブタスク・同期プリミティブ

```c
/* ABI 1.0 */
sgx_task_t *(*task_create)(void (*fn)(void *arg), void *arg,
                           uint32_t stack_bytes, unsigned prio,
                           bool sram_stack, const char *name);
bool        (*task_alive)(sgx_task_t *t);
int         (*task_join)(sgx_task_t *t, uint32_t timeout_us);
void        (*task_exit)(void);
sgx_task_t *(*task_self)(void);

sgx_mutex_t *(*mutex_new)(void);
int          (*mutex_lock)(sgx_mutex_t *m, uint32_t timeout_us);
void         (*mutex_unlock)(sgx_mutex_t *m);
void         (*mutex_free)(sgx_mutex_t *m);

sgx_sem_t   *(*sem_new)(uint32_t initial, uint32_t max);
int          (*sem_take)(sgx_sem_t *s, uint32_t timeout_us);
void         (*sem_give)(sgx_sem_t *s);   /* Core 0 callable */
void         (*sem_free)(sgx_sem_t *s);

sgx_queue_t *(*queue_new)(uint32_t item_bytes, uint32_t capacity);
int          (*queue_send)(sgx_queue_t *q, const void *item, uint32_t timeout_us);
int          (*queue_recv)(sgx_queue_t *q, void *item, uint32_t timeout_us);
void         (*queue_free)(sgx_queue_t *q);

/* ABI 5.19 */
sgx_task_t *(*task_create_core0)(void (*fn)(void *arg), void *arg,
                                 uint32_t stack_bytes, bool sram_stack,
                                 const char *name);
unsigned    (*core_id)(void);
```

- **`task_create()`**: Core 1 上に同一プログラム内のスレッドを作成します。`stack_bytes == 0` は 8192 B、最小 1024 B。`prio` は `0..20` で RTOS 優先度 `min(30, 20 + 2 * prio)` に変換されます。Core 0 からは呼べません（`NULL`）。
- **`task_create_core0()`（ABI 5.19）**: Core 0 上に計算専用サブタスク（最大 4 本）を作成します。Core 0 サブタスクはファイル・USB・描画などの Core 1 専用 API を呼べず、`sem_give()`（doorbell 経由通知）、`sleep_us()`、`yield()`、`stop_requested()`、`core_id()`、`program_id()` 等に制限されます。
- **同期プリミティブ**: すべての待ち関数は 20 ms 刻みで `sgx_stop_point()` を挟み、成功で `0`、時間切れ・エラーで `-1` を返します。`queue_new()` のバッファは PSRAM に確保され、上限は `item_bytes * capacity <= 256 KB` です。

### 5.4 動的モード 2 FB ライフサイクル・借用 API

```c
/* ABI 1.0 */
unsigned (*fb_borrow)(void **pages, unsigned max, uint32_t *page_bytes);
void     (*fb_return)(void);
/* ABI 4.0 (4.1 sorted, 4.3 Mode 7) */
unsigned (*fb_lend_spare)(int keep, void **pages, unsigned max,
                          uint32_t *page_bytes);
/* ABI 5.18 */
int      (*fb_release)(void);
int      (*fb_acquire)(unsigned pages);
```

- **`fb_release()`（ABI 5.18）**: モード 2 FB が未使用かつ借用中でなければ解放し、2.4 MB の PSRAM をシステムへ返します。成功（既解放含む）で `0`、使用中・借用中で `-SGX_EBUSY`。シェル `sgsh` はテキスト専用時にこれを呼んで PSRAM を空け、グラフィックスジョブのサスペンド中は呼ばずに保持します。
- **`fb_acquire(pages)`（ABI 5.18）**: モード 2 FB を再確保します（`pages = 0` で最大 4 ページ）。成功で確保ページ数、メモリ不足で `-SGX_ENOMEM`。
- **`fb_borrow()` / `fb_lend_spare()` / `fb_return()`**: FB ページ（各 614,400 B）を作業用 PSRAM としてキャッシュ窓経由で借用・返却します。借用元プログラムは `S->fb_lent_to` に記録され、プログラム終了時の `prog_cleanup()` で未返却分が自動返却・黒クリアされます。

### 5.5 タスク一覧・メモリ・コア統計 API

```c
/* ABI 3.1 (task_info.core added in ABI 5.19) */
void     (*mem_info)(sgx_mem_info_t *out);
unsigned (*task_info)(sgx_task_info_t *out, unsigned max);
/* ABI 5.17 */
void     (*core_stat)(sgx_core_stat_t *out);
/* ABI 5.19 */
void     (*core_stat_sub)(uint32_t *sub_pct_x10, uint32_t *sub_us);
/* ABI 5.34 */
void     (*core_stat_wait)(uint32_t *wait_pct_x10, uint32_t *wait_us);
```

- **`task_info(out, max)`**: `mb_lock()` 下で全 Core 1 タスク（`core = 1`）と `c0task_snapshot()` による全 Core 0 サブタスク（`core = 0`, `prio = 31`）を収集し、最大 32 タスクのスタック未使用量を計測して返します（`ps` コマンドの基盤）。`max == 0` で総タスク数のみ取得可能です。
- **`core_stat()` / `core_stat_sub()` / `core_stat_wait()`**: 直近 1 秒の Core 0 稼働率を「純描画時間（`busy`）」「PSRAM FB 取得待ち（`wait`）」「Core 0 サブタスク実行（`sub`）」「アイドル（`idle`）」に分けて取得できます。

### 5.6 ファーム内部 API（`src/sgx/sgx.h`）と回収フロー

シェル `sgsh` がジョブ管理のために直接呼び出すファーム内部 API は次のとおりです。公開 `sgx_api_t` には含まれません。

```c
int  sgx_spawn_builtin(sgx_entry_t entry, const char *title, uint32_t stack,
                       uint32_t flags, const char *path, const char *dir,
                       int argc, const char *const *argv,
                       const rbterm_sink_t *sink);
int  sgx_spawn_program(const char *path, const char *dir, int argc,
                       const char *const *argv, const rbterm_sink_t *sink);
int  sgx_spawn_image(const void *img, size_t n, const char *title,
                     const char *dir, int argc, const char *const *argv,
                     const rbterm_sink_t *sink);
bool sgx_prog_alive(int id);
int  sgx_prog_code(int id);
bool sgx_prog_suspend(int id);     /* id > 0: MB_SIGSTOP / c0task_suspend */
bool sgx_prog_resume(int id);      /* id > 0: MB_SIGCONT / c0task_resume */
bool sgx_prog_suspended(int id);
void sgx_prog_stop(int id);        /* stop_req=true (+ auto resume) */
void sgx_prog_force_stop(int id);  /* id > 0: MB_SIGKILL / c0task_kill */
void sgx_prog_release(int id);     /* keep=false; free slot when cleaned */
void sgx_force_stop(void);         /* session-wide emergency stop */
```

- **優先度と `keep` フラグ**: `sgx_spawn_*` で起動されたサブタスクはすべて `prio = 1`（RTOS 優先度 `22`）かつ `g->keep = true` で起動されます。`keep == true` の間は終了後も `prog[id]` スロットが保持され、シェルが `sgx_prog_code(id)` を読んで `sgx_prog_release(id)` を呼ぶまで再利用されません。
- **回収フロー (`task_entry` → `reap()` → `prog_cleanup()`)**:
  1. タスク終了時（`task_entry`, `sgx.c:539-560`）に未解放ミューテックスを最大 64 個まで自動解放し、入口タスクであればブロックストア書戻し・`rbterm_unbind_task`・`prog->stop_req = true; prog->done = true;` を行います。
  2. `reap()`（`sgx.c:4118-4187`）は割り込み禁止下の `reap_busy` フラグで再入を排他しつつ、終了タスクのスタック・TCB を解放します。シグナルによる強制終了（`!t->done`）時は `code = 128 + MB_SIGKILL` を設定します。
  3. 所属タスクが 0 になったプログラムに対し `prog_cleanup(g)` が走ります。借用中 FB の返却、ストリーム・`ra[]` ファイル・ブロックストア・PIO2・GFX 画像・オーバーレイ・`blk[]`（最大 48 枠）・同期オブジェクト（`obj[]`）・プログラム像をすべて自動回収します。
  4. セッション終了時（`sgx_session_end()`, `sgx.c:5530-5640`）は、まず全プログラムへ協調停止して最大 2 秒待機、ミューテックス保持タスクが残れば最大 20 秒待機（自タスク保持ロックによるデッドロック回避付き）した後、残存タスクを強制削除して全資源を解放します。

---

## 6. 3 言語マルチインスタンス連携と設計上の不変条件

### 6.1 各言語ランタイムのジョブ連携

- **mruby（`src/ruby/rbrun.c`）**: `RB_CHILD_MAX = 4` スロット（優先度 `22`）。`rb_child_open_ex()` でタスク単位の `rbterm_sink_t` を紐づけて起動します。フォアグラウンドスロット番号を `rb_fg_child` で管理し、背景・パイプ段の Ruby からは `take_key()` によるキー横取りや `rb_child_is_background()` による `Kernel#system` でのシェル状態破壊を防止しています。`mrbc` のコンパイル結果は `out_buf` に保持し、`job_reap()` でファイルへ書き出します。
- **MicroPython（`src/python/pyrun.c`）**: `PY_MAX_INST = 4` スロット（サブタスクの優先度 `22`）。通常の `-c` / スクリプト実行はタスク単位 `sink` を使いますが、フォアグラウンド REPL のみ `po.sink = NULL` ＋グローバル sink（`py_repl_sink = true`）で `PY.keys` から対話入力を受けます。`Ctrl-Z` でグローバル sink が外れても `fg` 復帰時に `py_repl_sink` を見て再接続します。
- **SG BASIC（`src/shell/sh_lang.c`, `src/basic/src/target/sgnano/`）**: `sgx_spawn_builtin()` 経由で SGX プログラム枠（スタック 128 KB、優先度 `22`）として起動されるため、サスペンド・再開・2 段階停止・資源自動回収は SGX サブタスクと完全に共通の機構で動作します。

### 6.2 守るべき不変条件と主要ソース索引

- **ミューテックス保持中は停止・終了させない**: M33BEATOS の `mb_sig_deliver()` と `mb_task_suspend()` は `t->owned != NULL` のタスクを止めず解放時まで遅延します。ロック取得が必須の箇所では `mb_mutex_lock_always()` を使用し、`MB_ERR_INTR` でロック未取得のまま進まないこと。
- **シェル本体（prio 20）よりサブタスク（prio 22）を低く保つ**: `start /s` の直後にサブタスクへ先走りさせず `MB_SIGSTOP` を届けるための前提条件です。
- **FB 解放は `sh_jobs_hold_fb()` を必ず確認する**: グラフィックスジョブがサスペンド中はモード 2 FB を解放せず、すべて終了・回収された時点で自動解放します。
- **`job_reap()` 呼び出し前に `j->kind` 等を退避する**: `job_reap()` は末尾で `memset(j, 0, sizeof *j)` を行うため、復帰後に `j` のフィールドを参照してはいけません。

| ファイル | 主な役割 |
|---|---|
| `src/shell/sh_child.c` / `sh_int.h` | 統一ジョブ表 `sh_jobs[8]`、起動・待機・2 段階停止・サスペンド/再開・パイプライン |
| `src/shell/sh_cmds.c` / `sh_main.c` / `sh_lang.c` | `jobs`/`fg`/`bg`/`start`/`detach`/`suspend`/`resume`/`ends`/`wait`/`sleep`/`&`、キー配信・出力制御 |
| `src/rtos/m33beatos.h` / `mb_kernel.c` | M33BEATOS カーネル、32 段優先度、POSIX 風シグナル、QMI 関所 |
| `src/rtos/mb_port_m33.c` / `mb_port_m33.S` | PendSV でのシグナルフレーム注入、`mb_sig_trampoline`、`svc 1` 復帰 |
| `src/sgx/sgx.c` / `src/sgx/sgx.h` | `prog[8]` / `task[24]` 管理、公開 ABI 実装、ファーム内部 `sgx_prog_*`、自動回収 `reap()` |
| `sdk/sgx/include/sgx_api.h` | 公開 SGX ABI ヘッダ（現行 ABI 5.36） |
| `src/ruby/rbrun.c` / `src/python/pyrun.c` | mruby・MicroPython 複数インスタンス管理、フォアグラウンドキー配信、強制停止 |
| `apps/ps/ps.c` | 外部 SGX コマンド `ps`（`api->task_info` による全タスク表示） |
