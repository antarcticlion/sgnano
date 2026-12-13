# SGNANO マルチタスク・メモリ・ジョブ制御・2 コア実行アーキテクチャ解説

> **対象読者**: SGNANO ファームウェア・SGX アプリ・3 言語スクリプトの開発者、およびコードベースを引き継ぐコーディングエージェント  
> **最終更新**: 2026-11-24（SGX ABI 5.19 / `alpha2`）  
> **関連文書**: [`sgx_abi.md`](sgx_abi.md) / [`machine_api.md`](machine_api.md) / [`DEVELOPMENT.md`](DEVELOPMENT.md) / [`README.md`](README.md)

本書は、RP2350B 上で動作する SGNANO の **RTOS（M33BEATOS）**、**Core 0 サブタスク実行基盤（`c0task`）**、**SRAM/PSRAM メモリ管理**、**3 言語・SGX 複数インスタンス実行**、**シェル `sgsh` の統一ジョブ制御**、および **ファイラー起動とシェル起動の違い** を体系的にまとめた独立解説書です。

---

## 1. 全体像：RP2350B の 2 コア非対称アーキテクチャ

SGNANO は RP2350B（ARM Cortex-M33 デュアルコア @ 302.4 MHz、FPU + RP2350 倍精度コプロセッサ DCP、SRAM 520 KB、内蔵 Flash 16 MB、QSPI PSRAM 8 MB）を以下の役割分担で運用します。

- **Core 0（表示・リアルタイム I/O 優先 + 空き時間サブタスク）**
  - VGA 走査線タイミング生成、ライン描画（テキスト / ローレゾ / ビットマップ / FB 合成）、FB 取得 DMA 調停、PT8211 音声出力、および Core 1 からの同期要求（`core0_exec`）を最優先で処理します。
  - **2026-11-24 の拡張（`c0task` / SGX ABI 5.19）**: 描画・音声の空き時間（Mode 1 で約 70%）を使い、Core 1 上のアプリから起動された子タスク（最大 4 本）を PSP 上でプリエンプティブ実行します。
- **Core 1（M33BEATOS による汎用 OS・アプリ・3 言語実行）**
  - 自作 RTOS **M33BEATOS** が動作し、ファイラー、USB ホスト、UART、LAN（lwIP/TLS）、音楽デコーダ（VGM/MP3/OGG/WAV）、シェル `sgsh`、SGX 外部プログラム、mruby / MicroPython / SG BASIC のすべてのアプリを動かします。
  - **設計原則**: シェルやファイラーからのアプリケーション起動（入口タスク）は常に **Core 1** で行い、並列計算などの子タスクだけを明示的に Core 0 へ起動します。

```mermaid
flowchart LR
    subgraph C0["Core 0 (描画・音声最優先)"]
        VGA["VGA Line ISR / DMA\n(最優先)"]
        R0["render_core0_loop\n(MSP)"]
        C0T["c0task サブタスク\n(PSP, 最大 4 本)\nSGX task_create_core0"]
        VGA -- "即時退避 (PendSV)" --> C0T
        R0 -- "アイドル時に突入 (SVC)" --> C0T
    end

    subgraph C1["Core 1 (M33BEATOS)"]
        R1["render 補助 (prio 0)"]
        PROF["prof (prio 2)"]
        SND["sndseq / music (prio 8-10)"]
        USB["usb / lan / uart (prio 10-14)"]
        APP["app 監督 / ファイラー (prio 16)"]
        SH["sgsh シェル (prio 18)"]
        APPS["SGX / BASIC / mruby / Python\n複数インスタンス (prio 18-29)"]
        IDLE["idle (prio 31)"]
    end

    APPS -- "Doorbell (c0_db)" --> C0T
    C0T -- "sem_give / Doorbell (sem_db)" --> APPS
    R0 <-- "QMI の関所 (MPU + mb_gate)" --> C1
```

---

## 2. Core 1 RTOS：M33BEATOS の全機能

ソース: `src/rtos/m33beatos.h`, `mb_kernel.c`, `mb_port_m33.S`, `mb_port_m33.c`, `mb_port_rp2350.c`, `mb_prof.c`

### 2.1 スケジューラと優先度設計

- **32 段階の固定優先度**: `0`（最上位）〜 `31`（`MB_PRIO_IDLE`、アイドルタスク専用）。数値が小さいほど高優先度。
- **同一優先度間のラウンドロビン**: 同じ優先度のタスクが複数ある場合、到着順（FIFO）で並び、設定されたタイムスライス（`slice_us`）で順番に実行します。
- **Tickless 動作**: 周期的な SysTick 割り込みを持たず、次に起きる期限（スリープ解除・タイムアウト・タイムスライス満了）にだけハードウェアタイマアラームを設定します。
- **プリエンプション上限（`mb_task_set_preempt_limit`）**: 指定した優先度 `limit` より高いタスク以外の横取りを一時的に抑止できます（協調的クリティカルセクション用）。

**主なシステムタスクの優先度マップ（2026-12-05 現行値）**

| 優先度 | タスク名 | 役割 |
|---|---|---|
| `0` | `render` | 2 コア協調描画の Core 1 ワーカー（WFE + SEV 待機、高負荷ラインの並列補助） |
| `2` | `prof` | 1 秒周期のタスク稼働率・スイッチ回数プロファイラ（`mb_prof`） |
| `6` | `cdviz` | 音楽 CD スペクトログラム解析 |
| `8` | `sndseq` | SMF / SGT 音源シーケンサー |
| `10` | `filer` / `lan` | ファイラー I/O 作業タスク / lwIP・CDC-ECM ネットワークタスク |
| `12` | `uart` / `compact` | UART 遠隔コマンド受信 / SRAM オンラインコンパクション |
| `14` | `usb` | TinyUSB 上流マスターホスト（ソフト `ep_pool` 48 枠） |
| `16` | `app` | アプリ監督タスク（フレーム周期の画面切替・ファイラー管理・SGX 回収） |
| `17` | `music` | VGM / MP3 / OGG / WAV デコーダ（音楽優先のため奇数段） |
| `18` | `music read` | 音楽ファイルの先読み |
| `20` | `sgsh` / 言語 VM / SGX `prio 0` | シェル `sgsh`、ファイラー起動の mruby / MicroPython / SG BASIC、SGX 入口（`BASE_PRIO = 20`） |
| `22` | 言語サブタスク / SGX `prio 1` | シェル起動の Ruby / Python / SG BASIC / SGX サブタスク（`start /s` 直後の確実な一時停止のためシェルより低く設定） |
| `22〜30` | SGX スレッド | SGX `task_create(..., prio, ...)`（`min(30, 20 + 2 * prio)`） |
| `31` | `idle` | アイドルタスク（WFI 待機） |

### 2.2 同期プリミティブと排他

| 機能 | API | 特徴 |
|---|---|---|
| ミューテックス | `mb_mutex_init` / `lock` / `unlock` | **優先度継承**（複数段の連鎖継承に対応）＋**再帰ロック**対応。保持中のタスクは `delete` / `suspend` 不可 |
| セマフォ | `mb_sem_init` / `take` / `give` / `give_isr` | カウンティングセマフォ。`give_isr` は割り込み（および Core 0 からの doorbell 通知）から安全に起床可能 |
| イベントフラグ | `mb_flags_init` / `wait` / `set` / `set_isr` / `clear` | 32 ビットフラグ。`ANY` / `ALL` / `CLEAR` モード対応 |
| メッセージキュー | `mb_queue_init` / `send` / `send_isr` / `recv` | 固定長要素のリングバッファ。満杯時の送信待ち・空時の受信待ちの両方に対応 |
| 短期排他 | `mb_lock` / `mb_unlock` | `BASEPRI` によるカーネル割り込みマスク（待機不可、短時間のみ） |

### 2.3 コンテキスト保存・ハードウェア保護・障害隔離

M33BEATOS はコンテキスト退避を 3 段階で最適化しています：
1. **整数レジスタ（常時）**: `r4-r11`, `lr`, `psp`, `psplim`。
2. **単精度 FPU（遅延保存）**: Cortex-M33 の `EXC_RETURN.bit4` と `FPCCR.LSPEN` により、浮動小数点命令を使ったタスクのみ `s16-s31` を退避・復元。
3. **RP2350 DCP 倍精度コプロセッサ（遅延保存）**: 初期状態は `CPACR.CP4` 無効とし、初めて `double` を実行したタスクの `UsageFault (NOCP)` でフラグを立て、以後そのタスクだけ `PXMD`/`PYMD`/`REFD` ⇔ `WXMD`/`WYMD`/`WEFD` を退避・復元。
4. **スタックオーバーフローハードウェア検出と隔離**: 各タスクのスタック下限を Cortex-M33 の **`PSPLIM`** レジスタに設定します。万一スタックが溢れると即座に `UsageFault (STKOF)` が発生し、`mb_fault_resume_pc()` フックを通じて SGX アプリのみを隔離終了（終了コード 139）させ、システム全体や画面表示を守ります。

### 2.4 POSIX 風シグナル機構

- シグナル番号 `1〜31`（`MB_SIGHUP`, `SIGINT`, `SIGKILL`, `SIGTERM`, `SIGSTOP`, `SIGCONT`, `SIGUSR1`, `SIGUSR2` 等）をサポート。
- 配送手段: `mb_kill(task, sig)`（タスク・ISR 両対応）、`mb_signal`、`mb_sigprocmask`、`mb_sigwait`、`mb_pause`。
- **計算ループへの非同期配送**: 待機中のタスクは `MB_ERR_INTR` で即時起床します。計算中で眠らないタスクにも、次のコンテキスト切替時にスタックへシグナルフレームを積むことでハンドラを割り込み実行し、`mb_svc` 経由で元の実行位置へ復帰します。
  - *（2026-11-24 修正記録）*: 以前は `mb_port_m33.S` の `mb_svc` でシグナルハンドラ復帰分岐に `dcp_restore` のローカルラベル `7:` が衝突していたため、名前付きラベル `.Lsvc_sig_ret` へ分離修正しました。
- **ミューテックス安全停止**: `MB_SIGSTOP` 受信時にミューテックスを保持しているタスクは、デッドロックを防ぐためアンロックするまで停止を遅延します。

### 2.5 QMI の関所（`mb_gate_*`）

RP2350 の QMI（QSPI バス）は Flash と PSRAM で共有されています。Core 0 がフレームバッファ（PSRAM）を DMA 読み出ししている最中に Core 1 が QMI へアクセスすると走査線描画が遅延（`fifo_stall` / `underrun`）します。

- Core 0 が FB 取得を開始すると `mb_gate_close_isr()` で「関所」を閉じ、Core 1 の MPU で Flash/PSRAM 領域をアクセス不可にします。
- 関所が閉じている間は、`qmi == 0`（SRAM のみで動く USB / UART 等のタスク）だけが走り続けます。
- Flash/PSRAM に触れたタスクは `MemManage` 例外 → `mb_gate_touched()` で自動的に `qmi` 印を付けて関所が開く（`mb_gate_open_isr()`）まで眠ります。PSRAM スタックを持つタスクは最初から `mb_task_set_qmi(t, true)` が付与されます。

---

## 3. Core 0 サブタスク実行基盤（`c0task`）と SGX ABI 5.19

ソース: `src/core0/c0task.h`, `c0task.c`, `c0task_m33.S`

### 3.1 なぜ必要か・基本設計

フレームバッファを使わない画面モード（Mode 0 / Mode 1 / Mode 5 / Mode 6 等）では Core 0 の描画占有率は約 25〜27% に過ぎず、約 **70%** の CPU 時間が `__wfe()` で余っています。一方で描画・音声・QMI 調停のリアルタイム性は絶対に損なえません。

そこで Core 0 に既存の描画ループ（MSP）とは完全に分離した軽量サブタスク実行器 `c0task` を設けました：

- **独立ベクタ表（`core0_vectors`, 272 B）**: Core 1 の M33BEATOS ベクタ表とは独立に、`UsageFault` (`0x00`)・`SVCall` (`0xE0`)・`PendSV` (`0xF0`) を Core 0 専用ハンドラ（`c0_usagefault` / `c0_svc` / `c0_pendsv`、計約 300 B、すべて `.time_critical.*` で SRAM 配置）へ差し替えます。
- **描画最優先のプリエンプション**:
  - `render_core0_loop()` が描画すべきラインも `core0_exec` 要求も無いときだけ `c0task_run_idle()` → `SVC` で PSP 上のサブタスクへ切り替えます。
  - VGA ライン割り込み（`vga_line_isr`）・FB 取得要求（`fe_try`）・Core 1 からの doorbell（`c0_db`, 優先度 `0xC0`）が発報すると、`c0_need_preempt = 1` を立てて `PendSV` を保留し、ISR 終了直後にサブタスクを退避して MSP の描画ループへ即座に戻ります。
  - 複数サブタスク（最大 `C0TASK_MAX = 4`）がある場合は 32 ライン（約 1 ms）ごとにラウンドロビンします。
- **S: フラッシュ書込時の QMI 退避**: `sysdisk.c` の `qmi_op()`（内蔵 Flash 消去・書込）前後で `c0task_pause_qmi()` / `c0task_resume_qmi()` を呼び、Flash/PSRAM 上のコードを実行する Core 0 サブタスクを安全に一時退避させます。
- **ハードウェア Spinlock 非消費**: pico-sdk のハードウェア spinlock 枠を消費しないよう、ARMv8-M アトミック命令（`LDAEXB`/`STREXB` による `__atomic_exchange_n`）で Core 0/1 間の排他（`c0_spin` / `sem_spin`）を行います。
- **Core 0 → Core 1 セマフォ通知**: サブタスクが `sgx->sem_give(sem)` を呼ぶと、リングバッファ（`SEM_RING_N = 16`）へ積んで `sem_db` doorbell を発報し、Core 1 の `core1_bell_isr` → `c0task_core1_bell_isr()` → `mb_sem_give_isr()` で Core 1 の待ちタスクを即時起床します。
- **保護と隔離**: `PSPLIM` によりサブタスクのスタックオーバーフローを検出し、`c0_usagefault` が VGA とシステム本体を止めずにサブタスクだけを `faulted + DEAD` にして MSP へ復帰します。Core 1 側の SGX `reap()` がこれを検知し、親プログラムのみを隔離終了（終了コード 139）します。

### 3.2 Core 0 サブタスクの API 境界

Core 0 サブタスクは `sgx->task_create_core0(fn, arg, stack_bytes, sram_stack, name)` で Core 1 タスクから起動します。

| 区分 | API |
|---|---|
| **Core 0 サブタスクから安全に呼べる API** | `core_id`, `task_alive`, `task_exit`, `task_self`, `stop_requested`, `yield`, `sleep_us`, `us`, `ms`, `utc_us`, `clock_set`, `random_seed`, `program_id`, `program_dir`, `program_path`, `vsnprintf`, `sem_give`（Core 1 起床）, `double` 演算（RP2350 DCP 自動切替） |
| **Core 1 専用 API（Core 0 からは呼ばない）** | ファイル I/O、端末出力、画面モード変更、動的メモリ確保（`sram_alloc`/`psram_alloc`）、`mutex_*`、`queue_*`、`sem_take`、`task_create` / `task_create_core0`、`spawn`、ネットワーク、音声再生 |

### 3.3 RP2350 並列実行のハードウェア特性と実測

1. **共有 XIP キャッシュ（16 KB）の競合**:
   - RP2350 の XIP キャッシュは Core 0 / Core 1 共有の単一ポートです。両コアが同時に PSRAM 上の大配列をストリーム読み書きすると QMI/XIP 帯域の奪い合いが発生します。
   - **計算データ・スタック（理想的にはホットカーネルも）を SRAM に配置する**ことで XIP 競合を回避でき、Mode 0/1 で高い並列効率が得られます。
2. **RP2350 DCP の `engaged` フラグ注意点（2026-11-24 修正）**:
   - `pico_double` の `__wrap___aeabi_dadd` 等は入口で `PCMP` により DCP の `engaged` フラグを確認し、`1` だと毎回低速な割り込み退避パス（`generic_save_state` / `generic_restore_state`、+約 50 cycles/FLOP）へ落ちます。
   - `c0task_core0_init()`・新規タスク切替時・`UsageFault` 時に `REFD`（`mrrc p4, #0, ..., c10`）で `engaged` フラグを確実にクリアすることで、Core 0 の倍精度演算は **2.16 倍高速化**（`2.88 → 6.22 MFLOPS`）されました。

#### 実機ベンチマーク実測（`apps/cpubench/cpubench.sgx`, RP2350B @ 302.4 MHz, 音楽なし）

| 条件 | DMIPS (SRAM) | DMIPS (PSRAM) | Linpack SP (SRAM) | Linpack DP (SRAM / PSRAM) | underrun / stall |
|---|---:|---:|---:|---:|---:|
| Mode 0 / Core 1 only | 417.4 | 381.3 | 60.05 MFLOPS | 7.20 / 2.65 MFLOPS | 0 / 0 |
| Mode 0 / Core 0 only | 355.5 | 330.7 | 51.64 MFLOPS | 6.22 / 2.28 MFLOPS | 0 / 0 |
| **Mode 0 / Dual (C1+C0)** | **667.7** *(1.60x)* | **532.3** *(1.40x)* | **104.48 MFLOPS** *(1.74x)* | n/a* / **2.85** MFLOPS | **0 / 0** |
| Mode 1 / Core 1 only | 417.4 | 380.8 | 60.02 MFLOPS | 7.18 / 2.65 MFLOPS | 0 / 0 |
| **Mode 1 / Dual (C1+C0)** | **619.5** *(1.48x)* | **499.0** *(1.31x)* | **95.99 MFLOPS** *(1.60x)* | n/a* / **2.81** MFLOPS | **0 / 0** |
| **Mode 2 (FB) / Dual** | **133.8** *(1C比 +15%)* | **112.0** | **20.24 MFLOPS** *(+19%)* | n/a* / 0.67 MFLOPS | **0 / 13** |

*\*Dual の Linpack DP (n=100) は 2 コア分で 164 KB を要するため SRAM アリーナ上限超えにより `n/a`。また `c0test.sgx` の完全 SRAM 常駐カーネル（64:36 配分）では Mode 1 で **1.55x** を記録。*

---

## 4. メモリ管理アーキテクチャ

ソース: `src/mem/vmem.h`, `vmem.c`, `appmem.h`, `appmem.c`, `ld/placement.cmake`

### 4.1 物理メモリマップと役割

| メモリ | 総容量 | 主な用途・アクセス規則 |
|---|---:|---|
| 内蔵 Flash | 16 MB | プログラム本体（冷たいコード）、フォント、辞書、内蔵システムドライブ `S:`（FAT12） |
| 内蔵 SRAM | 520 KB | 静的領域（`.text` 熱い関数・`.data`・`.bss`、約 338 KB）＋ **`vmem` 動的アリーナ（約 186 KB）** |
| QSPI PSRAM | 8 MB | **`pmem` 動的アリーナ全体（8 MB）**。キャッシュ窓（`0x11000000`）と非キャッシュ窓（`0x15000000`）の 2 つのアドレス窓を持つ |

- **SRAM 配置制約（`[sramfn] OK`）**: VGA ライン ISR・描画ループ・音声 ISR・`c0task` 切替ルーチン・QMI 停止中に走る関数群（対象 133 関数）は必ず SRAM に配置され、`scripts/check_sram_funcs.py` がビルド毎に Flash 参照ゼロを自動検証します。

### 4.2 `vmem`（SRAM アリーナ）と `pmem`（PSRAM アリーナ）

どちらも単一の連続領域を **寿命・確保方向** によって断片化を抑えながら管理します：

- **`VMEM_FIXED`（高位端から積み下げ、解放不可）**: 起動時に確保する VGA ラインリング（20 KB、32B 整列）などの永続バッファ。
- **`VMEM_PLANE` / `VMEM_HEAP_LOW`（低位端から先頭適合、解放・結合可）**: 画面プレーン（テキストグリフ行・ローレゾマップ/パターン・モード 7 ビットマップ）、SGX プログラム像、各言語 VM ヒープ、フレームバッファ等。
- **`VMEM_PLANE_HIGH` / `VMEM_HEAP_HIGH`（高位空き端から確保、解放・縮小可）**: LAN 送受信リング・タスク状態・長時間保持する小バッファを高位側へ寄せ、低位側に大きな連続空きを温存します。
- **ガードワード検査**: SRAM ブロックには見張り語が付き、`vmem_free` / `vmem_check` で破壊を検出します。

### 4.3 `music overlay`（56 KB）の貸出・回収機構

VGM 音源合成エンジンと OPL 領域（合計約 56 KB、`0x20052960..0x200605c0`）は SRAM アリーナ低位に置かれています。
- VGM を再生していない間は **貸出可能（`idle, lendable`）** として扱い、他の確保が通常空きで不足したときだけ一時貸出します（`vmem_lend_*`）。
- VGM 再生開始時に `vmem_lend_claim()` で取り戻します。`scripts/check_music_ovl.py` がオーバーレイ外からの不正呼び出しゼロ（`0 not allowed`）をビルド毎に検査します。

### 4.4 SRAM オンラインコンパクション（`vmem_compact_*`）

- テキスト行やファイラー一覧などの移動可能ブロックを所有者が `vmem_move_register()` で登録します（DMA / 割り込み参照ブロックは未登録＝固定）。
- 大きな連続空きが必要なとき、`vmem_compact_request(need)` が所有者タスクへ `MB_SIGUSR1` を送り、全所有者が安全点（`vmem_compact_point()`）で停止した瞬間にブロックを詰めてポインタをコールバックで更新します。

### 4.5 モード 2 フレームバッファの動的解放・再確保（SGX ABI 5.18）

モード 2 の RGB555 フレームバッファ（640×480×2 = 600 KB × 最大 4 ページ = **2.4 MB**）は PSRAM 低位先頭に確保されます。
- FB を表示しないモード（0 / 1 / 5 / 6 / 7）では、`app_fb_free()` / `sgx->fb_release()` で 2.4 MB を PSRAM アリーナへ解放し、アプリや複数言語 VM のヒープとして利用できます。
- `sgsh` は起動時および子ジョブ終了時（サスペンド中のジョブが FB を保持していない場合）に自動で FB を解放し、ファイラーへ戻るときに自動で再確保＆壁紙を再描画します。
- `set_mode(2 / 3 / 4)` または `sgx->fb_acquire(pages)` で必要なときに自動再確保されます。

### 4.6 アプリごとのヒープと自動回収

- **SGX / SG BASIC**: PSRAM 上に 64 KB 単位で自動伸縮するヒープ（`sgx_heap`）。`sgx_heap_reserve()` で最小予約量を指定可能。プログラム終了時に確保ブロック・ファイル・ソケット・同期部品・子タスク（Core 0/1 とも）をファーム側が一括解放します。
- **mruby / MicroPython**: 初期 64 KB から必要時に PSRAM へ自動拡張（最大 4 MB 程度、各インスタンス独立）。終了時に全解放され、メモリリーク 0 バイトを保証します。

---

## 5. 3 言語と SGX の複数インスタンス同時実行

2026-11-24 の大改造により、**SGX・SG BASIC・mruby・MicroPython のすべてが複数インスタンス同時実行**に対応しました。

### 5.1 同時実行スロット上限一覧

| 系統 | 定数 | 上限 | タスク実行コア | インスタンス分離の仕組み |
|---|---|---:|---|---|
| シェル統合ジョブ表 | `SH_JOBS_MAX` | **8** | Core 1 | `sh_jobs[]` で SGX / BASIC / Ruby / Python / sleep を統一管理 |
| SGX プログラム（`sgsh` 含む） | `MAX_PROGS` | **8** | Core 1 | `S->prog[]`（`prog_id = 0` が入口プログラム／シェル、`1..7` が子 SGX / SG BASIC） |
| SGX タスク総数 | `MAX_TASKS` | **24** | Core 1 / 0 | `S->task[]`（Core 1 タスクと Core 0 サブタスクの双方を追跡・回収） |
| Core 0 サブタスク | `C0TASK_MAX` | **4** | **Core 0** | `c0task.c` の `slots[]`（親プログラムの `prog_id` に紐づく） |
| mruby 子インスタンス | `RB_CHILD_MAX` | **4** | Core 1 | 独立スロット `rb_children[]` ごとに独立 `mrb_state`・ヒープ・PSRAM スタック（32 KB）を保持 |
| MicroPython インスタンス | `PY_MAX_INST` | **4** | Core 1 | `py_slots[]` ごとに PSRAM 上の独立 `mp_state_ctx_t`・GC 領域・スタック（64 KB）を保持し、タスク切替時に `mp_state_ctx` を切替 |
| SG BASIC インスタンス | （`MAX_PROGS` 枠） | 最大 **7** *(シェル内)* | Core 1 | `sgx_spawn_builtin()` により SGX プログラム枠へ独立した `sgb_vm_t` + `SgnanoCtx` を生成 |

- **出力の分離（`rbterm_sink_t`）**: フォアグラウンドは端末全体 sink、バックグラウンドおよびパイプラインの各段は **タスク単位の sink** を開始時に自分へ結び付けます。これにより複数言語を同時実行・パイプ接続しても stdout/stderr が混線しません。

### 5.2 3 言語クラスライブラリ（`Machine`）からの ABI 5.19 アクセス

3 言語のクラスライブラリ（`Machine`）から、現在のコア識別・Core 0 を含む全タスク一覧・Core 0 サブタスク稼働率を参照できます（詳細は [`machine_api.md`](machine_api.md)）。

| 機能 | Ruby (`Machine`) | Python (`machine` / `M`) | SG BASIC (`Machine`) |
|---|---|---|---|
| 実行中コア番号 (`0`/`1`) | `Machine.core_id` | `machine.core_id()` | `Machine.CoreId` |
| Core 0 稼働率 (`sub_pct`/`wait_pct` 含む、ABI 5.17/5.19/5.34) | `Machine.core_stat` | `machine.core_stat()` | `Machine.CoreStat(key$)` |
| 全タスク一覧 (`core` 列含む) | `Machine.tasks` | `machine.tasks()` | `Machine.TaskCount`, `Machine.TaskInfo(i, key$)` |

> **補足**: `task_create`（ABI 1.0）および `task_create_core0`（ABI 5.19）は **SGX 外部プログラム（C/C++）専用** です。mruby / MicroPython / SG BASIC の VM 本体は Core 1 の RTOS・メモリ機構上で動くシングルスレッド設計のため、言語スクリプト関数を直接 Core 0 へ渡す API は提供せず、Core 0 並列計算が必要な処理は SGX プログラムとして実装する方針です。

---

## 6. シェル（`sgsh`）の統一ジョブ制御

ソース: `src/shell/sh_int.h`, `sh_child.c`, `sh_cmds.c`, `sh_main.c`

`sgsh` はフォアグラウンド・バックグラウンド・サスペンド起動（SGX / SG BASIC / mruby / MicroPython / `sleep`）をすべて単一のジョブ表 `sh_jobs[8]` で管理します。待機用ラッパータスクを作らず、シェルタスク自身が各ジョブの生存監視・出力リング流し・終了コード回収を行います。ジョブ管理の詳細な内部動作・全コマンド仕様・SGX ABI については **[`docs/job_control.md`](job_control.md)**（PDF 版 `docs/job_control.pdf`）を参照してください。また、SGX 起動時には常駐モジュールをフラッシュへ退避して SRAM を空ける動的ロード機構（`src/mod/dynload.c`, `SPEC_dynload.md`）と連携します。

### 6.1 ジョブ制御コマンド一覧

| コマンド / キー | 構文 | 動作 |
|---|---|---|
| `&` | `cmd [args...] &` | バックグラウンド起動（ジョブ番号 `[id]` を付与して即プロンプトへ戻る） |
| `start` | `start [/f, /b] [/s] cmd [args...]` | OS/2 風起動。`/f` フォアグラウンド（既定）、`/b` バックグラウンド、`/s` サスペンド状態で起動 |
| `detach` | `detach cmd [args...]` | OS/2 風バックグラウンド・非対話起動（`start /b` 相当） |
| `jobs` | `jobs` | 実行中・サスペンド中の全ジョブ一覧（番号・状態・種別・コマンド名）を表示 |
| `fg` | `fg [id / %id]` | 指定ジョブ（省略時は最新ジョブ）をフォアグラウンドへ移行（サスペンド中なら自動再開、画面モード/FB も復元） |
| `bg` / `resume` | `bg [id \| %id]` | サスペンド中のジョブをバックグラウンドで再開（`MB_SIGCONT`） |
| `suspend` / `stop` | `suspend [id \| %id]` | 実行中のバックグラウンドジョブを一時停止（`MB_SIGSTOP`、Core 0 サブタスクも連動停止） |
| `ends` | `ends [-9\|-f] id \| %id ...` | 指定ジョブを終了。通常は停止要求後 500 ms 待機、`-9`/`-f`/`-force` で即時強制終了（`MB_SIGKILL` + Core 0 サブタスク即時終了） |
| `wait` | `wait [id \| %id]` | 指定ジョブまたは全実行中バックグラウンドジョブの完了を待機（Ctrl-C で待機のみ中断可） |
| `Ctrl-Z` | *(フォアグラウンド実行中)* | 実行中ジョブをサスペンドしてプロンプトへ戻る。画面モード・FB を保持したままシェル画面へ復帰 |
| `Ctrl-C` | *(フォアグラウンド実行中)* | 停止要求を送出。2 秒応答しなければ自動的に強制終了へ移行 |
| `ps` | `ps` *(S:/sbin/ps.sgx)* | Core 1 (`C1`)・Core 0 (`C0`) を含む全システムタスクの状態・優先度・スタック残量・稼働時間を表示 |

> **なぜ `kill` ではなく `ends` か**: SGNANO の用語規約（[`DEVELOPMENT.md`](DEVELOPMENT.md)）では穏当な表現を採用し `kill` を使用しない方針であり、また csh 互換構文のブロック終端語 `end`（`foreach ... end` / `while ... end`）との衝突・混乱を避けるため **`ends`** を採用しています。

### 6.2 ジョブの状態遷移

```mermaid
stateDiagram-v2
    [*] --> Running_FG : 通常起動 / start /f
    [*] --> Running_BG : cmd & / start /b / detach
    [*] --> Suspended : start /s

    Running_FG --> Suspended : Ctrl-Z (画面/FB 退避)
    Running_FG --> Reaped : 正常終了 / Ctrl-C
    Running_BG --> Suspended : suspend / stop
    Running_BG --> Running_FG : fg
    Running_BG --> Reaped : 正常終了 (sh_bg_poll 回収) / ends
    Suspended --> Running_BG : bg / resume
    Suspended --> Running_FG : fg (画面/FB 復元)
    Suspended --> Reaped : ends (または exit 時一括停止)
    Reaped --> [*] : スロット解放・FB 自動解放
```

### 6.3 サスペンド時の画面・FB 保持とシェル終了時クリーンアップ

- **FB 保持（`holds_fb`）**: Mode 2/3/4 の FB を使う SGX アプリを `Ctrl-Z` でサスペンドした場合、シェルはテキスト画面へ戻りますが **FB メモリは解放せずに保持** します。`fg` で戻すと描画内容そのまま再開できます。
- **Core 0 サブタスクとの連動**: 親プログラムに対する `suspend` / `resume` / `ends` / `Ctrl-C` / 終了は、`sgx_prog_suspend` / `resume` / `force_stop` 経由でそのプログラムが起動した Core 0 サブタスクにも自動連動します。
- **シェル終了時（`sh_bg_shutdown`）**: `exit` / `Ctrl-D` でシェルを抜ける際、サスペンド中を含む全ジョブに停止要求→最大 2 秒待機→未終了ジョブへ強制終了→全スロット解放を行い、リソース残留ゼロでファイラーへ復帰します。

---

## 7. ファイラーからの起動とシェルからの起動の違い

同じ `.sgx` / `.rb` / `.py` / `.bas` ファイルでも、**ファイラーから直接起動した場合**と**シェル `sgsh` から起動した場合**では、セッション構造・画面管理・同時実行・入出力の振る舞いが明確に異なります。

| 観点 | ファイラーからの直接起動 | シェル（`sgsh`）からの起動 |
|---|---|---|
| **起動トリガ** | ファイラー上でファイルにカーソルを合わせて `Enter`（またはコンテキストメニュー `!` ポップアップ起動、遠隔コマンド `RBRUN`/`PYRUN`） | ファイラーで `F6`（または `H` / `Shift+F6`）で `sgsh` を開き、コマンド入力（通常 / `&` / `start` / `detach` / パイプ） |
| **セッション構造** | 起動したアプリ自体が **入口セッション（単独占有）** となる。SGX/BASIC は `prog_id = 0`、mruby は親スロット `R`、MicroPython は先頭スロット `0` を直接使用 | **`sgsh` 自身が `prog_id = 0`（SGX セッションの親）** として常駐し、起動された全アプリは子インスタンス（SGX/BASIC は `prog_id = 1..7`、Ruby は `rb_children[0..3]`、Python は `py_slots[0..3]`）として生成される |
| **同時実行** | 原則 1 アプリ（ただし SGX アプリ自身が `spawn` や `task_create` / `task_create_core0` を呼ぶことは可能） | **最大 8 ジョブ同時実行**（3 言語＋SGX の混在・同種複数インスタンス・パイプライン実行が可能） |
| **ジョブ制御** | なし（`ESC` / `Shift+ESC` で終了のみ） | `start` / `detach` / `&` / `jobs` / `fg` / `bg` / `resume` / `suspend` / `stop` / `ends` / `wait` / `Ctrl-Z` / `Ctrl-C` がすべて利用可能 |
| **画面・FB 管理** | ファイラーのモード 2 FB（壁紙）を維持したまま起動し、終了後にファイラー画面へ復帰。コンテキストメニュー `!` の場合はファイラー画面の上のポップアップ窓（`SGX_RUN_POPUP`）で実行 | `sgsh` 起動時に **モード 1 へ移行して FB（2.4 MB）を自動解放**。子が FB モードを使った場合は子終了時（サスペンド保持中を除く）に再び FB を解放。`sgsh` の `exit` 時に FB を再確保し壁紙を再描画してファイラーへ復帰 |
| **入出力・リダイレクト** | 画面端末（`rbterm`）へ直接出力。パイプ・リダイレクトなし | タスク単位 `rbterm_sink_t` 経由。リダイレクト（`>`, `>>`, `<`, `2>`, `>&`）、パイプ（`\|`, `\|&`）、バッククォート展開、VT220 エスケープ・256 KB バックログ（PgUp/PgDn）に対応 |
| **終了時の挙動** | テキスト出力があった言語・アプリは終了後に最下行へ実行時間を表示し「何かキーで戻る」待ちに入る（`SGX_F_ESC_KEY` 等の画面アプリは即復帰） | 終了コードが `$status` / `$?` に入り、待機なしで即座に次のプロンプト（`% `）へ戻る |
| **引数とカレントディレクトリ** | 引数なし（遠隔 `RBRUN` は最大 4 引数）。カレントディレクトリはファイラーが開いているフォルダ | 任意の引数・ワイルドカード展開・変数展開を渡せる。カレントディレクトリは `sgsh` の `cd` 先 |
| **Core 0 サブタスク** | SGX アプリから `task_create_core0()` を利用可能（アプリ終了・強制停止時に自動回収） | 同様に SGX 子アプリから利用可能。さらにシェルの `suspend` / `resume` / `ends` / `Ctrl-Z` / `exit` に連動して Core 0 サブタスクも制御・回収される |

---

## 8. 開発者・コーディングエージェント向け指針

### 8.1 絶対に破ってはいけない不変条件

1. **`[sramfn] OK`（Flash 参照ゼロ）**: 描画・音声・`c0task` 切替・ISR から呼ばれる関数を Flash へ落とさないこと（ビルド末尾の `check_sram_funcs.py` で毎回確認）。
2. **`music overlay: 0 not allowed`**: VGM オーバーレイ領域内の関数を許可リスト外から直接呼ばないこと。
3. **描画無欠損の厳守**: 実機検証時は `@SG COUNTS` で `underrun=0`、`recover=0`、`late_lines=0`（Mode 1 では `fifo_stall` 増分 `0`）を確認すること。
4. **Core 0 からの禁止 API 呼び出し厳禁**: Core 0 サブタスクから M33BEATOS の `mb_mutex` / `mb_queue` / `vmem_alloc` / ファイル I/O / 画面操作を呼ばないこと（デッドロック・QMI 破壊の原因）。
5. **ハードウェア Spinlock を新規消費しない**: pico-sdk の spinlock 枠は上限近いため、Core 0/1 間の新しい軽量ロックは `c0task.c` と同様に ARMv8-M アトミック命令（`__atomic_exchange_n`）を用いること。
6. **メモリリークゼロ**: アプリ・ジョブの起動前後で `@SG MEM` の SRAM / PSRAM 空き容量が一致することを確認すること。
7. **穏当な用語規約**: 割り込みは「発報」、停止コマンド・説明では「終了 / 停止 / `ends`」を使い、ドキュメント・UI に `kill` を使わないこと（[`DEVELOPMENT.md`](DEVELOPMENT.md)）。

### 8.2 主要ファイル索引

| 領域 | ファイル |
|---|---|
| Core 1 RTOS (M33BEATOS) | `src/rtos/m33beatos.h`, `mb_kernel.c`, `mb_port_m33.S`, `mb_port_m33.c`, `mb_port_rp2350.c`, `mb_prof.c` |
| Core 0 サブタスク基盤 (`c0task`) | `src/core0/c0task.h`, `c0task.c`, `c0task_m33.S` |
| 描画・QMI 調停・統計 | `src/video/vga.c`, `render.c`, `src/storage/sysdisk.c`, `src/app/report.c` |
| メモリ管理（SRAM / PSRAM / FB 動的解放） | `src/mem/vmem.h`, `vmem.c`, `appmem.h`, `appmem.c`, `src/main.c` |
| SGX ランタイム・ABI 5.19 | `sdk/sgx/include/sgx_api.h`, `src/sgx/sgx.c`, `docs/sgx_abi.md` |
| 3 言語複数インスタンス・`Machine` | `src/ruby/rbrun.c`, `rbchild.h`, `mrb/rbmachine_mrb.c`, `src/python/pyrun.c`, `modmachine.c`, `prelude.py`, `src/basic/src/target/sgnano/target_sgnano.c` |
| シェル `sgsh` 統一ジョブ制御 | `src/shell/sh_int.h`, `sh_child.c`, `sh_cmds.c`, `sh_main.c` |
| 検証・ベンチマーク・ユーティリティ | `apps/abitest/c0test.c`, `apps/cpubench/cpubench.c`, `apps/ps/ps.c` |

### 8.3 標準検証コマンド

```sh
# 1. ファーム + 主要 SGX ビルド（SRAM_FREE_BYTES / [sramfn] OK / music overlay 確認）
ninja -C build sgnano c0test cpubench ps

# 2. 静的解析（変更・追加した全 C ファイルで警告・エラー 0 件）
cppcheck --enable=warning,performance,portability --check-level=exhaustive \
    --suppress=missingIncludeSystem --inline-suppr --error-exitcode=1 \
    -I src -I sdk/sgx/include <files...>

# 3. SWD 実機書き込み
./scripts/flash_swd.sh

# 4. 実機テスト（シェル sgsh 上で実行）
A:/c0test.sgx          # 23/23 PASS（Core 0 サブタスク・DCP・並列速度・Mode 1/2 描画）
A:/c0test.sgx loop &   # ps で C0 表示 -> suspend %1 -> resume %1 -> ends %1
A:/c0test.sgx stkof    # Core 0 STKOF 隔離終了の確認
A:/cpubench.sgx        # Dual / Core 1 / Core 0 の Dhrystone + Linpack 比較計測
```
