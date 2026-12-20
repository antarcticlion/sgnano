# comrun（.COM の CPU エミュレーションハーネス）

2026-12-15。ユーザーの指示「sgnano 本体で拡張子 com ファイルを CPU エミュレーションしながら
sgnano の本体に繋いでうごかすハーネスを作る」「エミュレーションタスクも標準入出力などを
他のタスクに繋げる」「cpuguess の判定コア ABI でターゲット CPU を特定する」
「comrun.sgx として実装したあと、ファームウェアに入れて comrun が無くても実行できるように」
による。今後は変更をまず `apps/comrun/` の単体 `comrun.sgx` で直して確かめ、確定したら
ファームに埋め込む（ファーム側は `comrun.sgx` の像を埋め込むだけで、ソースは共有しない）。
**【追記 2026-12-15】ABI 5.46 で Z80（CP/M-80 `.COM`）も動く。末尾の追記節を見ること。**

## 使い方

```
S:/bin/comrun.sgx [--cpu=auto|x86|6502|z80] file.com [args...]
```

- `--cpu` を省くと `auto`。ファイルを読み込み、SGX ABI 5.45 の `sgx_api_t.cpu_guess` で
  `SGX_CPU_X86` / `SGX_CPU_6502` を決めて実行する。`SGX_CPU_UNKNOWN` は
  `comrun: unknown CPU ...` で終了コード 2。`--cpu=` で上書きもできる。
- `file.com` の後ろの引数は、CP/M-65 では pblock の FCB 2 つとコマンド行へ、
  DOS では PSP の FCB 2 つと 0x80 のコマンド行へ入る。
- ファームに組み込んだ後は、`S:/bin/comrun.sgx` が無くても次のように走らせられる。
  - シェルから `.com` を直接: `A:/hello.com`、`run A:/hello.com [args...]`
  - シェルの組み込みコマンド: `comrun A:/hello.com [args...]`
  - ファイラーで `.COM` を Enter
- 単体の `comrun.sgx` は `apps/comrun/` に残す（ファームへ入れる前の試しと、今後の改造元）。

## 作ったもの

- `apps/comrun/comrun.c`: ハーネス本体（SGX アプリの入口 `sgx_main`）。
  - 先に全ファイルを読み、`cpu_guess` ABI で振り分ける。
  - 6502: CP/M-65 の再配置可能 `.COM` を 0x0200 に読み、2 本の 4 ビット再配置表を
    適用する（1 本目は ZP の下駄 0、2 本目は TPA ページ 2）。再配置表の位置に 165 バイトの
    pblock（FCB 2 つ・コマンド行）を置き、header+4 の `JMP` を 0xFF00 の BDOS 入口へ向ける。
    入口は header+7、戻りは 0xFF02 の KIL、ハードウェアスタックの戻り番地で CCP 呼び出しを
    まねる。BDOS は 0（終了）・1（入力）・2（出力）・6（直接入出力）・9（$ 終端文字列）・
    10（行入力）・11（入力あり）・12（版 0x22/0xF0）などを実装。入口と終わりはそれぞれ
    標準入力・標準出力へ繋ぐ。
  - 65C02: `cpu6502.c` に `is_65c02` を足し、comrun は常に 65C02 互換で走らせる。
    公式 NMOS 命令はそのまま、65C02 の追加命令（`STZ`・`BRA`・`PHX/PLX/PHY/PLY`・
    `INC A/DEC A`・`TSB/TRB`・`BIT #imm/zp,x/abs,x`・`(zp)` の ALU/STA/LDA・`JMP (abs,X)`）を
    実行できる。既定の `is_65c02=false` は従来の NMOS（非公開命令の扱いも含む）。
  - x86: 16 ビット DOS `.COM` を 0x100 に読み、PSP（先頭に INT 20h、FCB、0x80 のコマンド行）を
    作り、64KB セグメント（CS=DS=ES=SS=0x1000）・SP=0xFFFE で `cpu386.c`（486DX モデル、
    x87 あり）を実アドレスモードで走らせる。IVT の INT 21h/20h を 0xF000 の小さなスタブ
    （INT20h は `MOV AH,4Ch; INT 21h`）へ向け、0xF0100 を停止番地にして DOS の INT 21h を
    処理する。AH=00/01/02/06/07/08/09/0A/0B/0C/0E/19/1A/25/2A/2C/30/35/3F/40/4A/4C を実装
    （3F は標準入力のみ、40 は標準出力・標準エラー出力のみ）。その他は CF=1・AX=1 を返す。
- 標準入出力とタスク接続:
  - 画面出力は `sgx_api_t.term_write`、エラーは `term_write_err`（無ければ term_write）、
    入力は `stdin_read`（パイプ・リダイレクト）、入力が繋がっていない端末・ファイラーでは
    `key(true)` のキー入力を使う。`stdout_is_tty` も参照する。
  - SGX のシェル子として走るので、`echo X | comrun prog.com | cat > out` のような
    パイプ・リダイレクト・バックグラウンドでは、シェルが子タスクの sink を結び、
    comrun の入出力が他のタスク（シェルや隣の段）へそのまま繋がる。
  - 入力がリダイレクト・パイプのときは、CP/M-65 の関数 1・DOS の AH=01 のエコーを抑える
    （端末からの入力のときはエコーする）。EOF は CP/M-65 では 0x1A、DOS の入力では AL=0x1A。
- ファームウェア組み込み:
  - `CMakeLists.txt` で `comrun.sgx` を `build/generated/comrun_image.c`（`comrun_image`）へ
    埋め込み、`ld/placement.cmake` で `.rodata` をフラッシュへ置く（ファームの SRAM は増やさない）。
  - シェル: `sh_lang_t` に `SH_LANG_COM` を足し、拡張子 `.com` を言語ファイルとして扱う
    （直接実行、`run`、パイプの段）。`start_sgx`/`run_sgx` が組み込みの `comrun_image` を
    `sgx_spawn_image` で起動し、引数に `.com` の絶対パスとその後ろの引数を渡す。組み込み
    コマンド `comrun` も足した。
  - ファイラー: `.COM` を Enter で開く経路を追加し、`rbrun.c` が `R.is_com` のとき
    `sgx_session_start(comrun_image, ...)` で起動する。
  - `S:/bin/comrun.sgx` は無くても動く（あれば単体の新しい版をシェルから直接使える）。

## 確かめたこと

- ホスト `scripts/test_comrun.py`: **14 OK / 0 NG**（ASan+UBSan、`scripts/host_cpu/comrun_host.c` の
  疑似 SGX API で `comrun.c` を動かす）。
  - host sgcc で作った 6502/65C02/x86 の `.COM` が `cpu_guess` で正しく振り分けられ、
    画面出力が一致。
  - 手組みの CP/M-65 6502 エコー `.COM` と DOS x86 エコー `.COM` にパイプ入力 `hello! 123` を
    与え、エコーなしで同じ文字列が出ることを確認。
  - DOS の終了コード 7 の `.COM`、x86（286/287）の x87 `.COM` が `FPU_OK`、未知のバイナリと
    存在しないファイルの拒否。
- 実機（RP2350B）で単体 `A:/comtest/comrun.sgx`（110,188 B）をシェルから実行し、
  ZMODEM で出力ファイルを戻してバイト確認:
  - `DEV6502.COM`（6502）・`DEV65C02.COM`（65C02）・`DEVX86.COM`（x86）→ どれも
    `42 DEV6502\r\n`、`ASMFPU.COM`（x87）→ `6 FPU_OK`。
  - `echo HELLO6502 | comrun A:/comtest/ECHO6502.COM > O...` → `HELLO6502\n`、
    `echo HELLOX86 | comrun A:/comtest/ECHOX86.COM > O...` → `HELLOX86\n`、
    `comrun A:/comtest/DEVX86.COM | cat > O...` → `42 DEV6502\n`。
  - すべて終了コード 0。
- ホスト回帰: `scripts/test_sh.py` 64 場面 / 0 NG（`comrun` usage を追加）、
  `scripts/test_sgcc_6502.py` 88 OK / 0 NG、`scripts/test_make.py` 10 OK / 0 NG。
- 新規・変更分の `cppcheck --check-level=exhaustive`（`comrun.c`・`comrun_host.c`・
  `cpu6502.c`）は 0 件。
- ファーム組み込み後: `ninja -C build sgnano` 成功、`SRAM_FREE_BYTES=181677`、
  `[sramfn] OK`（組み込み comrun の像はフラッシュ、SRAM は増えていない）。
- 実機 RP2350B で組み込み comrun を確認（`S:/bin/comrun.sgx` は置いていない。
  `STAT S:/bin/comrun.sgx` が No such file or directory のとき）:
  - シェルのログに外部パスではなく組み込みの `[sgx] spawned comrun as program 1` /
    `[sgx] program 1 (comrun) ended (code 0)` が出る。
  - `A:/comtest/DEV6502.COM > BD6502.TXT`（直接実行）、`run A:/comtest/DEV65C02.COM > ...`、
    `comrun A:/comtest/DEVX86.COM > ...` がすべて終了コード 0、出力ファイルは
    `42 DEV6502\r\n`。
  - `echo BUILT6502 | A:/comtest/ECHO6502.COM > BE6502.TXT` → `BUILT6502\n`、
    `echo BUILTX86 | run A:/comtest/ECHOX86.COM > BEX86.TXT` → `BUILTX86\n`、
    `A:/comtest/DEVX86.COM | cat > BPIPE.TXT` → `42 DEV6502\n`（組み込み comrun 同士の
    パイプ/タスク接続）。
  - ファイラーで `A:/comtest/WAIT6502.COM` を Enter: `[sgx] run comrun (comrun, 249 KB at
    0x1178d600, stack 32 KB)`、画面に `OK` を出して BDOS 1 の入力待ちになり、キーを送ると
    `[sgx] program 0 (comrun) ended (code 0)` / `WAIT6502.COM ended (code 0)` で一覧へ戻った。
  - 試験後 `A:/comtest/` を削除し、ファイラーを `A:/`（64 項目）へ戻した。
  - 注: この実機確認のあと、`comrun.c` の `cppcheck` の整理（const・未使用代入）と
    INT 20h スタブの `MOV AX,4C00` 化（1 バイト追加）を行った。動作は同じで、
    最終ビルドはホスト試験（`test_comrun` 14 OK / 0 NG）で確認した。

## まだできないこと（次の段）

- CP/M-65 のファイル入出力（BDOS 15〜）と DOS のファイル入出力（AH=3C/3D/3E/41/42 など）。
- CP/M-65 の pblock/argv を読むプログラムの `argc`/`argv` 対応は、pblock の配置まで。
- 6502 の非公開命令は従来どおり NMOS のみの実行（comrun は 65C02 モードなので 65C02 の
  公式命令として解釈できる番号はそちらが優先される）。
- 65816（将来対応）。x86 の VGA・キーボード・ファイル等の DOS 環境は持たない。

## 2026-12-15 追記: 65C02 で始まる .COM の CPU 判別

- **見つけたこと**: sgas の 65C02 テストで、入口が `STZ`（0x64）で始まる
  `D65C02.COM` を組み立てて `comrun` で動かすと、ホスト・実機とも止まった。
  `scripts/host_cpu/comrun_host.c` の `cpu_guess` 経由で調べると、`src/sgx/cpu_guess.c` の
  `cg_is_cpm65` が入口の命令を NMOS 6502 の長さ表 `cg6502_len` で検査していたため、
  65C02 追加命令の `STZ` を 0 と判定し、CP/M-65 ヘッダを認めずに x86 採点へ進み、
  x86 の点数が上回って `SGX_CPU_X86` を返していた。x86 の `.COM` として走らせたため
  アプリが止まった。
- **対処**: `src/sgx/cpu_guess.c` の `cg6502_len` に 65C02 の公式追加命令
  （TSB/TRB, STZ, (zp) モード, BIT #/zp,x/abs,x, INC/DEC A, PHX/PLX/PHY/PLY,
  BRA, JMP (abs,X), WAI/STP）の長さを足し、`cg6502_branch` に `BRA`（0x80）を追加。
  `scripts/test_cpu_guess.py` に 65C02 の `STZ`/`BRA` で始まる CP/M-65 .COM の検査を
  足した（**17 OK / 0 NG**）。
- **確かめ**: ホスト `comrun` で `D65C02.COM` が `SGANO65C02 OK` を出して終了コード 0。
  `scripts/test_comrun.py` **14 OK / 0 NG**。ファームの最終ビルド（`SRAM_FREE_BYTES=181677`）を
  実機（RP2350B）へ書き込み、起動後の組み込み comrun で `D65C02.COM` が
  `SGANO65C02 OK\r\n` を出して終了コード 0、シェル組み込み `cpuguess` が同じ .COM を
  `6502` と判定することを確認した（詳細は `docs/notes/sgas_6502.md` の「実機の確かめ」）。
  ABI の形は変わらない（5.45 のまま）。


## 2026-12-15 追記: Z80（CP/M-80 .COM）対応

ユーザーの指示（ロードマップの「comrun とファームの Z80 対応」）による。ABI を
**5.46** に上げ、`cpu_guess` の戻り値に `SGX_CPU_Z80`（3）を足した。

- **cpu_guess**（`src/sgx/cpu_guess.c`）:
  - CP/M-80 の `.COM` は 0x0100 から始まり、先頭が 3 バイトの `JP`（C3）であることが
    多い。飛び先が 0x0100〜0x0100+長さにあり、近く（先頭 256 バイト）に DOS の
    `INT 21h`/`INT 20h` が無ければ `SGX_CPU_Z80` を返す。DOS の `.COM` が C3 で
    始まるのは `RET` だけなので、これで分ける。8080 のコードも Z80 の器でそのまま
    動くため Z80 として扱う。
  - 先頭が `JP` でない Z80 コードは、`ED`/`DD`/`FD`/`CB` の接頭辞・`JR`・`DJNZ`・
    `EXX`・`EX AF,AF'` などの Z80 固有の命令を点数にして拾う（x86 の点数が低いときだけ）。
  - 6502 の CP/M-65 `.COM` 判定を先に行うので、6502 の `.COM` は今までどおり 6502。
- **comrun**（`apps/comrun/comrun.c`）:
  - `--cpu=z80`（別名 `cpm80`）を受け付け、`cpu_guess` が `SGX_CPU_Z80` を返したら
    Z80 で走らせる。
  - ファイルを 0x0100 に読み、`apps/lib/cpu/cpu_z80.c` をページ表つき 64KB で初期化。
    SP=0xFD00、PC=0x0100、停止番地 0x0005（CP/M の BDOS 入口）で走らせる。
    `CALL 5` の戻り先はハードウェアスタックから取る。
  - BDOS は 0（終了）・1（文字入力）・2（文字出力）・6（直接入出力）・9（`$` 終端文字列）・
    10（行入力）・11（入力あり）・12（版 0x22）・13/14/25/26/32/37 を実装。
  - `--cpu=` の解析にあった余分な `ai++` を直し、`--cpu=z80 file.com` が正しく
    ファイルを読むようにした。
  - CP/M-80 のコマンド行（0x0080 の TAIL）と `argc`/`argv`、ファイル入出力はまだ渡していない。
- **ファーム**: `comrun.sgx` を `cpu_z80.c` 込みで組み直し（133,388 B）、ファームに
  埋め込む像も更新した。シェル・ファイラーの `.COM` 実行経路は CPU を問わないので
  変更なし。シェル組み込み `cpuguess` は `z80` を表示する。
- **確かめたこと**:
  - `scripts/test_comrun.py` **18 OK / 0 NG**: sgcc の Z80 `.COM` を自動判別して
    `42 DEV6502\r\n`、手組みの CP/M-80 エコー `.COM` が `--cpu=auto` と
    `--cpu=z80` の両方で入力をそのまま返す（パイプ入力）。
  - `scripts/test_cpu_guess.py` **19 OK / 0 NG**: 既存の x86/6502/65C02 に加え、
    CP/M-80 の `JP` で始まる `.COM` と素の Z80 コードを Z80 と判定。
  - `scripts/test_sh.py` **65 scenes / 0 NG**（`cpuguess S:/bin/z80.com` → `z80`）。
  - ホストの comrun で sgcc の総合 Z80 テスト `core_z80.com` を走らせ、`CORE_OK`・
    終了コード 0 を確認。
  - ファーム `ninja -C build sgnano` 成功（RAM 残り 181,021 B）。
  - 未確認: 実機 RP2350B での Z80 `.COM` 実行（ファームを書き込んでの確認はまだ）。


## 2026-12-16 68000 ハーネス・グラフィックブリッジ・共通ベンチマーク

ユーザーの指示（2026-12-15〜16）による。comrun を 68000 と sgnano 専用のグラフィック
ブリッジへ広げ、x86/6502/Z80/68000 共通のテキスト・グラフィック版ベンチマークを追加した。

### 68000 ハーネス（`apps/comrun/m68krun.c` / `m68krun.h`）

- 1MB（`0x000000..0x0FFFFF`）のメモリ模型で、次の 4 形式を同じ `cpu68000` の上で動かす。
  - sgcc フラット `.bin`: 0x0000 の固定ベクタ表、`TRAP #15` で D0=0 終了（D1 状態）/
    D0=1 文字出力（D1 文字）。
  - OS-9/68K モジュール: `4AFC`、ヘッダパリティ・24 ビット CRC、`M$Exec`・データ領域・
    初期化表（`M$IData`）・ポインタ参照表（`M$IRef` のコード/データ 2 表）、
    `TRAP #0` の inline コード（`F$Exit`・`F$Mem`・`F$Sleep`・`F$Id`・`F$Perr`・`F$Time`・
    `I$Dup`・`I$Read`/`I$ReadLn`・`I$Write`/`I$Writeln`・`I$GetStt`/`I$SetStt`・`I$Close` など）。
  - CP/M-68K `.68K`: `601A`/`601B`、ベースページ 0x400、再配置表（語単位・長語組）、
    `TRAP #2` の BDOS（0 終了・1 入力・2 文字出力・6 直接入出力・9 文字列・10 行入力・
    11 入力あり・12 版など）と `TRAP #3` の BIOS、`RTS` 終了。
  - Human68k `.X`: `4855`、再配置表、PSP・環境・コマンド行、F-line `$FFxx` の DOS
    （`_PRINT`・`_GETCHAR`・`_PUTCHAR`・`_EXIT2` ほか）と `TRAP #15` の IOCS。
- 終了状態はシェルへ返す。標準出力・標準エラー・標準入力は comrun の既存の口を通り、
  シェルのパイプ・リダイレクト・他タスクへ繋がる。
- `cpu_guess` は ABI **5.47** で `SGX_CPU_68000 = 4` を返す（`src/sgx/cpu_guess.c`、
  `sdk/sgx/include/sgx_api.h` と隣リポジトリの SDK 写し 2 か所）。`cpuguess` は
  `68000` と表示する。`scripts/test_cpu_guess.py` 24 OK / 0 NG。
- シェル・ファイラー:
  - シェルは `.68k`/`.x` を `.com` と同じ comrun 経路で直接実行する。組み込み `comrun` は
    拡張子を問わず comrun に渡せるようにし（`sh_child_run_comrun()`）、`.bin` や OS-9 の
    拡張子なしモジュールも `comrun ファイル` で走らせる。
  - 以前は `sh_main.c` のコマンド判別に `.68k`/`.x` が無く、`C68ECHO.68K` が
    `Command not found` になっていた。`lang_file_name` と `stream_lang_bit` に追加した。
  - ファイラーは `68K`/`X` を COM 経路へ、`rbrun.c` の `com_is_com` も `.68k`/`.x` を
    受け付ける。`FILER_REV_MINOR` を 180 にした。
- ホスト `scripts/test_comrun.py` **41 OK / 0 NG**、`scripts/test_sh.py` **66 scenes / 0 NG**。
- 実機 RP2350B（ファーム書き込み・`check_cores.sh` ok）で `A:/d68` の 4 形式を確認:
  - `comrun SGCC68.BIN > SGCC.OUT` → `SGCC68 OK\r\n42\r\n`、終了状態 0。
  - `echo OS9LINE | comrun OS9ECHO > OS9.OUT` → `OS9_OK\r\nLINE\r\nOS9LINE\r\n`、終了状態 5。
  - `echo HELLO | C68ECHO.68K HELLO > CPM.OUT` → `CPM68K OK\r\n5HELLO\n`、終了状態 0。
  - `echo HUMANLINE | H68ECHO.X > HUM.OUT` → `H68K\r\nHUMANLINE\n!`、終了状態 6。
  - `cpuguess SGCC68.BIN OS9ECHO C68ECHO.68K H68ECHO.X` が 4 つとも `68000`、終了状態 0。

### グラフィックブリッジ（sgnano 専用、`apps/comrun/gfxbridge.h`）

sgcc の 4 CPU ターゲットに組み込みの `gfx_*` を追加し、各 CPU の普段使わない割り込み番号で
comrun へ送る。comrun は SGX API の `set_mode(SGX_MODE_TEXT_BM8 | SGX_MODE_NO_TEXT)`・
`bm_vram()`・`bm_palette()`・`rgb()`・`bm_flush()` を使って 320x200x8 のビットマップへ描く。
フレームバッファは `/gfx.h`（sgcc の内蔵ヘッダ）の関数で操作する。

| CPU | 呼び方 | 引数 |
|---|---|---|
| x86 | `INT 21h`、`AH = 0x60 + op`、`BX` = 引数並び | 16 ビット little-endian×5 |
| 6502 | BDOS `Y = 0x60 + op`、`A/X` = 引数並び | 16 ビット little-endian×5 |
| Z80 | `CALL 5`、`C = 0x60 + op`、`DE` = 引数並び | 16 ビット little-endian×5 |
| 68000 | `TRAP #15`、`D0 = 0x6700 + op`、`A0` = 引数並び | 32 ビット big-endian×5 |

- op: 1 `gfx_open`、2 `gfx_clear(color)`、3 `gfx_pixel(x,y,color)`、
  4 `gfx_line(x0,y0,x1,y1,color)`、5 `gfx_fill_rect(x,y,w,h,color)`、
  6 `gfx_palette(idx,r,g,b)`、7 `gfx_present`、8/9 `gfx_ms` の下位/上位 16 ビット、
  10 `gfx_key`、11/12 `gfx_checksum` の下位/上位 16 ビット（画面全体の FNV-1a 32 ビット）。
- `gfx_open()` はモード 7（テキストなし）を開き、RGB222 の 64 色を既定パレットに入れる。
  `gfx_present()` は `bm_flush`、`gfx_key()` は通常の入力（EOF やパイプでは -1 ですぐ返る）。
- `gfx_ms` と `gfx_checksum` は下位/上位を 2 回の呼び出しで受け取り、16 ビット CPU でも
  32 ビット値を得る。68000 の非フラット形式（OS-9/Human68k/CP/M-68K）で `gfx_*` を使うと
  コンパイルエラー（このブリッジは comrun のフラット `.bin` 専用）。
- sgcc 側: `sgcc_pp.c` に `<gfx.h>` を追加。`target_z80.c`・`target_6502.c`・
  `target_68000.c` に組み込みラッパー、`apps/sgcc/x86_runtime.s` と `target_x86_rt.inc` に
  x86 のラッパーを追加（`test_sgas.py` 143 OK でバイト一致を確認）。
- ホストの `scripts/host_cpu/comrun_host.c` は疑似ビットマップ・パレット・`ms` を持つ。

### 共通ベンチマーク

- `apps/crossbench/crossbench.c`（テキスト版）: エラトステネスの篩（2000 まで、303 個・
  合計 `0x00043A3A`）・挿入ソート（96 個、hash `0x174B4345`）・文字列/メモリ自己検査・
  CRC32（`0xF483035C`）。`putchar`/`puts`/`putint` と自前の出力だけ、CRLF、ANSI なし、
  80 桁以内、32 ビットは `unsigned long`。45 行、`RESULT PASS`。x86/6502/Z80/68000
  （フラット・Human68k・CP/M-68K・OS-9）で出力がバイト単位で一致する。
- `apps/crossbench/crossbench_gfx.c`（グラフィック版、sgnano 専用）: 320x200x8 に
  80x50 の整数プラズマ模様（4000 矩形）を描き、直線 64 本・矩形 20 個・点 128 個を重ねる。
  画面チェックサムはプラズマ `0xAE352705`、図形後 `0x1071CC87`、4 CPU で一致。
  `gfx_key()` でキーを待つが、リダイレクト・パイプ実行ではすぐ終わる。
- `scripts/test_crossbench.py`: **61 OK / 0 NG**。8 つのテキスト版（4 CPU + 68000 3 形式）と
  4 CPU のグラフィック版をビルド・実行し、出力の CRLF/80 桁/ASCII、結果、チェックサムを
  確認。既定の `scripts/test_all.sh` に追加した。`--out DIR` で実機へ送るバイナリを残す。

### 実機の最終確認（2026-12-16）

- `ninja -C build sgnano sgcc` 成功。`build/sgx/comrun.sgx` **167,656 B**、
  `build/sgx/sgcc.sgx` **304,928 B**。`scripts/flash_swd.sh build/sgnano.elf` は
  `Verified OK`、`scripts/check_cores.sh` は `ok`。
- `A:/d68` に `scripts/test_crossbench.py --out` のバイナリを送り、シェルから実行して
  出力を ZMODEM で回収した:
  - テキスト版 4 形式 `CROSS68.BIN` / `CROSS68H.X` / `CROSS68C.68K` / `CROSS68O.OS9`:
    いずれも 1,962 B の出力がホストとバイト一致、`RESULT PASS`、終了状態 0。
  - グラフィック版 4 CPU `GFX86.COM` / `GFX65.COM` / `GFX80.COM` / `GFX68.BIN`:
    すべて `OPEN OK`・`RESULT PASS`、画面チェックサムはプラズマ `0xAE352705`・
    図形後 `0x1071CC87`、終了状態 0。実機の `PLASMA ms` は x86 `0x262`、
    6502 `0xA55`、Z80 `0x124F`、68000 `0x36B7`（CPU コアのサイクル数は粗いので
    時間の絶対値は参考値）。
- 試験後 `A:/d68` のファイルとフォルダを遠隔コマンドで削除し、ファイラーを `S:/bin`
  （82 項目）に戻した。


## 2026-12-17 実機 RP2350B の共通ベンチマーク（オブジェクトリンク生成・`A:/crossbench`）

- 2026-12-17、実機のシェルから新 `sgcc.sgx`（像 **671,272 B**・再配置 **7,786**、ファイル
  **702,416 B**）を使い、`crossbench.c` / `crossbench_gfx.c` の各ターゲットで `-c` により
  `.O` を作り、その `.O` 単体をリンクして実行ファイルを生成（同時に `--disasm-out` で
  全体逆アセンブリ `.DIS`）、`-d` で `.O` の逆アセンブリ `.ODIS` を出力した。
  11 種 × 3 手順の 33 コマンドがすべて終了状態 0。ホストの同じソースからの生成物と、
  実行ファイル 11 本・`.O` 11 本は **22 / 22 バイト一致**、`.DIS`/`.ODIS` 22 本は実機の
  パス `A:/crossbench/` の差を除き **22 / 22 一致**した。
- **`A:/crossbench/` に残した 44 ファイル**:
  - テキスト版: `CROSS86`（x86 8086、`.COM`）、`CROSS65`（6502、`.COM`）、`CROSS80`
    （Z80、`.COM`）、`CROSS68`（68000 フラット、`.BIN`）、`CROSS68H`（Human68k、`.X`）、
    `CROSS68C`（CP/M-68K、`.68K`）、`CROSS68O`（OS-9、`.OS9`）の各 `.O`・実行ファイル・
    `.DIS`・`.ODIS`（例 `CROSS86.O` / `CROSS86.COM` / `CROSS86.DIS` / `CROSS86.ODIS`）。
  - グラフィック版: `GFX86`（x86、`.COM`）、`GFX65`（6502、`.COM`）、`GFX80`（Z80、
    `.COM`）、`GFX68`（68000 フラット、`.BIN`）の各 `.O`・実行ファイル・`.DIS`・`.ODIS`。
- **全 11 本の実機実行チェック**: シェルから `echo | comrun <実行ファイル> > out` で実行し、
  11 本すべて終了状態 0。テキスト版 7 本は出力 **1,962 B** がホスト（x86）とバイト一致
  （`RESULT PASS`、篩 `count=303 sum=0x00043A3A`、sort `hash=0x174B4345`、CRC
  `0xF483035C`）。グラフィック版 4 本は `OPEN OK`・`RESULT PASS`、画面チェックサムは
  プラズマ `AE352705`・図形 `1071CC87`、時間は `PLASMA ms`/`TOTAL ms` が x86
  `0x24C`/`0x26C`、6502 `0xAF8`/`0xB5D`、Z80 `0x1243`/`0x12D8`、68000 `0x34BA`/`0x3618`
  （CPU コアのサイクル数は粗いので絶対値は参考）。
- 一時フォルダ `A:/cbwork/`（ソース・`sgcc.sgx`・スクリプト・ログ・実行出力）は削除し、
  `A:/crossbench/` だけを残した（ファイラーは `A:/` ルート、n=65）。


## 2026-12-17 ファイラーの `.OS9` 実行・`.BIN` の扱い・`A:/crossbench` 13 フォルダ再編と M33

- ファイラー（Rev01.181）: `.OS9` を comrun の実行ファイルとして Enter で開くようにした
  （`src/filer/filer.c` の `open_file` と `src/ruby/rbrun.c` の `com_ext`）。`.COM` / `.68K` /
  `.X` / `.OS9` をファイラーから走らせたときは終了コード 0 でも画面を残して
  `finished (0) 実行 X.XXX 秒 -- press any key` を 29 行目に出し、戻ったあともファイラーの
  29 行目に名前と実行時間を残す（`R.is_com`、`sgx_finish`）。
- **`.BIN` は 2026-12-17 ユーザー指示によりファイラーから起動しない**。`.BIN` は CD-ROM の
  生イメージ用（`vimg_is_image_ext`）のまま。68K フラット実行ファイルの `.BIN` はファイラーから
  起動せず、ISO9660 の probe を通さない 40KB 未満の `.BIN` は
  `mount: ISO9660 PVD (CD001) not found` の窓を出して留まる（以前はファイラータスクの中で
  `vimg_mount` が読み待ちに入り、ウォッチドッグで再起動した）。68K フラット実行はシェルの
  `comrun`（`RUN.CSH`）で行う。`CROSS68.BIN` / `GFX68.BIN` をファイラーから Enter しても
  再起動しないことを実機で確認。※40KB 以上の `.BIN` の CD-ROM マウントは未確認。
- 実機ファイラー実行確認（build `alpha3-2026.12.2+g032538d4-dirty`、`Rev01.181`、`lang=ja`）:
  `.COM` / `.X` / `.68K` / `.OS9` の 9 本（`CROSS86`・`CROSS65`・`CROSS80`・`CROSS68H.X`・
  `CROSS68C.68K`・`CROSS68O.OS9`・`GFX86`・`GFX65`・`GFX80`）が終了コード 0・実行時間表示
  （例 `CROSS86.COM` 1.771 秒、`CROSS68H.X` 11.833 秒）・キー待ち・`RESULT PASS`・戻り後の
  29 行目メモまでを確認した。
- `A:/crossbench/` を 13 フォルダに再編（各フォルダに `<name>.c`・`.O`・実行ファイル・
  `.DIS`・`.ODIS`・`BUILD.CSH`・`RUN.CSH`、ルートに `SGCC.SGX`・`README.TXT`）:
  - テキスト 8: `CROSS86` `.COM`、`CROSS65` `.COM`、`CROSS80` `.COM`、`CROSS68` `.BIN`、
    `CROSS68H` `.X`、`CROSS68C` `.68K`、`CROSS68O` `.OS9`、`CROSSM33` `.SGX`。
  - グラフィック 5: `GFX86` `.COM`、`GFX65` `.COM`、`GFX80` `.COM`、`GFX68` `.BIN`、
    `GFXM33` `.SGX`。
  - 全 13 フォルダで `source A:/crossbench/<name>/BUILD.CSH` と `RUN.CSH` が終了状態 0、
    `RESULT PASS`（GFX はチェックサム `0xAE352705` / `0x1071CC87`）を確認した。旧フラット
    44 ファイルは削除。`A:/crossbench/SGCC.SGX` は新 `sgcc.sgx`（像 675,904 B・再配置 7,786、
    ファイル 707,048 B、SHA-256 `0a06794e90149b8b8026fbef084be4a1fa195a6bc2836a94b3ca7d59141737f4`）。
    `S:/bin/sgcc.sgx` は置いていない（未更新）。
  - `.CSH` の台本を読むと exFAT・NTFS の 2MB キャッシュが PSRAM の空きを 2 つに割り、
    続いて動かす `comrun` の子（2,342,568 B）が載らないことがあった（実測 `largest free 1,873,088 B`、
    `[pmem] cannot allocate sgx program ...` / `[sgx] spawn comrun: not enough PSRAM for the program`）。
    `sgx_spawn_image` の先頭で `fs_cache_release()` を呼んで 2MB を返してから子を載せるように修正
    （2026-12-17。`src/sgx/sgx.c`）。台本からの `RUN.CSH` → `comrun` も動く。

## 2026-12-18 ゲストのファイル入出力（CP/M の BDOS・DOS の INT 21h、E-4）

- `apps/comrun/comfile.inc`（`comrun.c` が取り込む。comrun のソースの並びを 7 か所で持っているので別の .c にしない）:
  SGX の ABI には丸ごと読む・丸ごと書くしか無いので、開いたファイルは中身を丸ごとメモリに持ち、
  閉じるとき（とプログラムの終わり）に変わっていれば `write_file` で書き戻す。1 つ 1MB・同時に 8 つまで。
  パスはゲストの名前のまま（相対はプログラムのフォルダから）。
- CP/M（Z80 と CP/M-65）: BDOS 15 開く・16 閉じる・19 消す・20 順に読む・21 順に書く・22 作る・23 名前の変更・
  26 DMA・33/34/40 位置を指して読み書き・35 大きさ・36 位置。FCB の EX・S2・CR で順の位置を数え、
  開いた番号は割り当ての所に印 0xC5 と一緒に持つ。終わりは 0x1A で埋める。CP/M-65 は誤りでキャリーを立て、
  既定の DMA はコマンド行の受け場。`?` の印（ワイルドカード）・ドライブの指定は見ない。
- DOS: 3Ch 作る・3Dh 開く・3Eh 閉じる・3Fh/40h 読み書き（ハンドル 5 から）・41h 消す・42h 位置・56h 名前の変更。
  長さ 0 の書き込みはその位置で切る。誤りは 2（無い）・4（多すぎる）・5（拒否）・6（無効なハンドル）。
- **前からの不具合を直した**: INT 21h の受け手から戻るとき、積んだフラグを IRET でそのまま戻していたので、
  受け手が立てた CF（誤り）が消え、DOS の誤りがゲストに届いていなかった（今までの 3Fh/40h の誤りも同じ）。
  受け手のあとの CF・ZF を戻したフラグに写す。
- 試し: `test_comrun.py` に Z80・x86・6502 の 3 本（sgas で組む。作る→書く→閉じる→開き直す→読んで出す→
  名前の変更→消す、DOS は位置の移動と無いファイルの AX=2 も）。74 OK。ホストの `comrun_host.c` に
  `write_file`・`remove`・`rename` を足した。
- 残り: 68000 の形式（Human68k・CP/M-68K・OS-9）のファイル入出力、DOS の FCB の呼び出し（0Fh〜24h）、
  sgcc の非 M33 の `fopen` などをこの呼び出しにつなぐこと（E-1）。実機は未確認。

## 2026-12-19 終わりの行に、どの CPU のどの形式を走らせたかを出す

- ファイラーから `.COM`・`.X`・`.68K`・`.OS9` を走らせたときの終わりの画面の状態の行と、戻ったあとの 29 行目の
  時間のメモを、`名前 (Z80 CP/M-80)` の形にした。形式は x86 DOS・6502 CP/M-65・6502・Z80 CP/M-80・68000 OS-9・
  68000 CP/M-68K・68000 Human68k・68000 flat。
- 決めるのは `cpu_guess_format`（`src/sgx/cpu_guess.c`）。comrun が `cpu_guess` にファイルの中身を渡したときに
  ファームが控え（`sgx_cpu_format`）、`rbrun.c` の `sgx_finish` が使う。comrun が実際に見分けたものと食い違わない。
- 試し: `test_cpu_guess.py` 49 OK（形式の名前も）。
- 【実機 2026-12-19】ファイラーから 6 形式（68000 flat のほか全部）を走らせ、両方の行に出るのを確かめた。
