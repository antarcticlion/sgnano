# Z80 エミュレータコア（`apps/lib/cpu/cpu_z80.c`）

2026-12-15。パッチ 2 の他 OS 実行ファイル（CP/M-80・MSX-DOS など）へ向けた Z80 の共通 CPU 部品。
`docs/notes/z80_variants.md` にまとめた系統差のうち、まず **Zilog NMOS を既定**とし、
**CMOS モデル**（`OUT (C),0` が `FFh`）を切り替えられる形にした。

## API

`cpu6502` / `cpu8086` と同じ並びの口。

```c
void cpu_z80_init(cpu_z80_t *c, rd, wr, ctx);
void cpu_z80_init_model(cpu_z80_t *c, cpu_z80_model_t model, rd, wr, ctx);
void cpu_z80_set_io(c, io_rd, io_wr);
void cpu_z80_set_int_ack(c, ack);
void cpu_z80_reset(c);
uint32_t cpu_z80_step(c);             // 1 命令（または割り込み受理）の T ステート数
uint32_t cpu_z80_run(c, max_cycles);
void cpu_z80_set_irq(c, bool level);
void cpu_z80_nmi(c);
```

- `cpu_z80_t` は主レジスタ（A/F/B/C/D/E/H/L）・裏レジスタ・IX/IY/SP/PC・I/R・IFF1/IFF2・IM・
  HALT・EI 遅延（`ei_pending`）・`wz`（MEMPTR）・`q`（直前のフラグ更新結果）・`p` を持つ。
- メモリは 256 ページ x 256 バイトの表（`rd_page` / `wr_page`）で直に読める所を速くし、
  NULL のページだけコールバックを呼ぶ。I/O は `io_read` / `io_write`（既定は読み FFh・書き捨て）。
- `stop_pc` / `stop_pc_en` で `run` を止められる。

## 命令

- 基本命令・CB・DD/FD・ED・DDCB/FDCB を実装。非公式の IXH/IXL/IYH/IYL、SLL、DDCB/FDCB の
  レジスタ写し、ED の NEG / RETN / IM 別名、`IN (C)` / `OUT (C),0` も含む。
- フラグは S/Z/Y/H/X/PV/N/C。SCF/CCF は **Q モデル**（直前がフラグ更新命令なら A の X/Y、
  そうでなければ A|F の X/Y）を入れ、CP/CPI の非公式ビット、`LDI`/`LDIR`/`INIR`/`OTIR` などの
  ブロック命令の X/Y・H・PV（繰り返し中は PC 上位バイトや Banks の式）も入れた。
- WZ（MEMPTR）は主要な規則（`LD (nn),A` は `(A<<8)|((nn+1)&FF)`、`LD A,(nn)` / ED の `LD (nn),rr` は
  `nn+1`、`LD (BC/DE),A` は `(A<<8)|(BC/DE+1)&FF`、`ADD HL,rr` / `ADC/SBC HL,rr` は元の HL+1、
  `JP/CALL cc,nn` は条件に関係なく `nn`、`EX (SP),HL` は積んだ値、`(IX/IY+d)` は実効番地、
  BIT は既存/実効番地の上位バイトを使う）を再現した。
- R レジスタは M1 のたびに下位 7 ビットだけ増える（DD/FD や CB/ED の接頭辞も 1 回ずつ）。
- EI は IFF1=IFF2=1 とし、次の 1 命令だけ割り込みを抑える。HALT は 4 T ずつ進み、
  NMI/IRQ で解除。IM 0/1/2・NMI のベクタとスタックを実装（IM 2 は `I` と割り込みデータ）。

## 系統差・残り

**【訂正 2026-12-15】** この節の「未対応」は、同日の追記節
「2026-12-15 系統差の追加」で実装した。以下は当時の記録として残す。

- いま切り替えられるのは NMOS と CMOS の `OUT (C),0` の差だけ。
  - NMOS の `LD A,I/R` の「命令の途中で割り込みを受けると P/V に古い IFF2 が入る」不具合は、
    1 命令をまとめて実行するこの口では扱っていない（`p` はテスト用に保持）。
  - Z80 の CMOS 各種の SCF/CCF の癖、U880 の OUTI キャリー、R800 の追加命令・Z180 の命令は未対応。
  - NEC μPD9002 の Z80 互換モードは `cpu8086.c`（V30 側）に載せる方針（z80_variants.md 5a）。
- 8080 としての切り替え（`LD A,I/R` などの 8080 との差を吸収するモード）はまだ無い。

## 確かめ（2026-12-15）

- **SingleStepTests/z80（MIT、各命令 1,000 通り）** を `scripts/host_cpu/ss_z80.c` +
  `scripts/test_cpu_z80.py` で照合。**ページ表あり・関数だけの両方**で、レジスタ・代替レジスタ・
  フラグ（非公式ビット含む）・WZ・Q・P・EI・IFF・IM・メモリ・I/O・サイクル数を全部比べた。
  - 代表セット（`scripts/test_cpu_z80.py` の既定、各 50 件）: **0 opcodes NG**。
  - 基本 0x00〜0xFF（CB/DD/ED/FD を除く 252 命令、各 2 件）: **全 OK**。
  - ED の有効な範囲（0x40〜0x7F・0xA0〜0xBB、各 3 件）: **全 OK**。
  - DD/FD・DDCB/FDCB の代表（各 3〜20 件）: **全 OK**。
  - 途中で見つけて直したもの: ADD HL,rr は S/Z/PV を保存して X/Y だけ結果の上位から取る、
    LDI/LDIR・CPI/CPIR・INIR/OTIR の繰り返し中の X/Y は PC 上位バイト、INIR/OTIR の H/PV は
    Banks の式、CP の X/Y はオペランド、ED の ADC/SBC HL の rr 抽出ずれ、WZ の規則。
- **ユニットテスト** `scripts/test_cpu_z80_unit.py`（ASan + UBSan + `-Wall -Wextra -Werror`）:
  **34 OK / 0 NG**。リセット、基本命令、SCF/CCF の Q、DAA、I/O、NMOS/CMOS の `OUT (C),0`、
  **【訂正 2026-12-15】系統差の追加後は 134 OK / 0 NG（下の追記節）。**
  EI の遅延、IM 1/IM 2/NMI のベクタ・スタック・サイクル数、`stop_pc`、`run` の上限。
  `scripts/test_all.sh` に追加した。
- `cppcheck --check-level=exhaustive --enable=warning,style,performance,portability`
  で `cpu_z80.c` 指摘 **0 件**。
- 未確認: 実機（RP2350B）での実行速度、実物の CP/M-80 / MSX-DOS のプログラムでの実行、
  ZEXDOC / ZEXALL（SingleStepTests で命令単位は確認したが、CP/M ハーネスは comrun 対応後）。


## 2026-12-15 系統差の追加（U880 / Z180・HD64180 / R800 / μPD9002）

ユーザーの指示で、`cpu_z80_model_t` に次のモデルを追加した。既定は Zilog NMOS のまま。

| モデル | 何を再現するか |
|---|---|
| `CPU_Z80_MODEL_NMOS` | Zilog NMOS（既定。SCF/CCF の Q、`OUT (C),0 = 00h`） |
| `CPU_Z80_MODEL_CMOS` | CMOS 相当（`OUT (C),0 = FFh`） |
| `CPU_Z80_MODEL_U880` | MME U880（OUTI/OUTD/OTIR/OTDR の C を保存） |
| `CPU_Z80_MODEL_Z180` | Z180 / HD64180（拡張命令、非公式命令のトラップ、DAA の差） |
| `CPU_Z80_MODEL_R800` | ASCII R800（MULUB/MULUW、SLL=SLA、非公式形の NOP） |
| `CPU_Z80_MODEL_UPD9002` | NEC μPD9002 の Z80 互換モード（フラグ規則 R1〜R19） |

`CPU_Z80_MODEL_HD64180` は `CPU_Z80_MODEL_Z180` の別名。

### U880

- `OUTI` / `OUTD` / `OTIR` / `OTDR` のあと、C を実行前の値のまま残す。
  Zilog NMOS は B=1・HL=FFFFh のときに C を消す（実機テストで知られる差）。
- `INI` / `IND` も C を保存する形にした（u880 crate の実装に合わせた。
  実機で INI まで確かめた資料は見つかっていない）。
- `OUT (C),0` は NMOS と同じ 0。SCF/CCF は NMOS の Q モデルのまま。

### Z180 / HD64180

- 追加命令: `MLT rr`、`TST r/n/(HL)`、`IN0 r,(n)` / `IN0 (n)`、`OUT0 (n),r` /
  `OUT0 (n),0`、`TSTIO n`、`SLP`、`OTIM` / `OTDM` / `OTIMR` / `OTDMR`。
- 不正命令トラップ: Z180 が認めない命令（IXH/IXL/IYH/IYL、SLL、DDCB/FDCB の
  レジスタ写し形、`IN (C)` / `OUT (C),0`、未定義 ED）を実行すると、
  命令の先頭 + 長さ - 1 をスタックに積み、PC=0 へ飛ぶ。`trapped` と
  `trap_len` に記録する。Y90-180 の「積んだ PC から長さを引くと先頭」に合わせた。
- `DAA` は減算（N=1）の上位補正を C だけで決める。`DEC A` で A=00h になった
  あとの `DAA` は Z180 が F9h、Z80 が 99h。
- `SLP` は `sleeping` を立てて HALT と同じ待ちに入る。割り込み禁止でも INT で
  次の命令から再開する（Y90-180 の説明）。NMI は通常の NMI 処理。
- **クロック数**: 追加命令は Z180 の状態数（MLT 17、TST 10、IN0 12、OUT0 13、
  TSTIO 12、SLP 8、OTIM/OTDM 14、OTIMR/OTDMR 16）を返す。既存の Z80 命令は
  Z80 の T ステートのままで、Z180 の 3 クロック M1 や待ち状態の違いは入れていない。
- **未実装**: MMU、DMA、タイマー、シリアル、ITC レジスタなどの周辺機能。
  Z180 の正確な全命令タイミング。

### R800

- `SLL`（CB 30〜37）は SLA と同じ（ビット 0 に 0）。
- `MULUB A,r`（ED C1/C9/D1/D9/E1/E9/F1/F9）: A×r を HL へ。S=0、Z=結果 0、
  P/V=0、C=結果が 8 ビットに収まらない、H/N は保存。
- `MULUW HL,rr`（ED C3=BC、ED F3=SP）: HL×rr の 32 ビットを DE:HL へ。
  S=0、Z=32 ビットが 0、P/V=0、C=上位 16 ビットが 0 でない、H/N は保存。
- `IN F,(C)`（ED 70）は公式命令としてフラグだけを更新する。
- DDCB/FDCB のレジスタ写し形（z≠6）は 4 バイトの NOP。
- DD/FD の意味の無い組み合わせは 2 バイトの NOP。R800 が認める DD/FD 命令だけを
  実行する。
- ED の NEG / RETN / IM の別名の多く、`OUT (C),0`（ED 71）は 2 バイトの NOP。
- `MULUB` は 14、`MULUW` は 36 T ステートを返す。その他の命令は Z80 の
  T ステートのままで、R800 のページ単位の命令フェッチ短縮・待ち・リフレッシュは
  入れていない。
- **未実装**: R800 のフラグ 3/5 ビットの独自規則（資料が無い）、割り込みの
  4 モード・7 段の優先度、内部コンフィグレジスタ、24 ビットアドレス、
  ED D3/E3 の MULUW（実機では正しい積にならないという報告があるが式が不明）。
- MAME の R800 実装（`z80.lst` の `r800:` 上書き）を参考にした。MAME も
  フラグ 3/5・ページ待ち・リフレッシュ・割り込み段は未実装。

### μPD9002（Z80 互換モード）

`CPU_Z80_MODEL_UPD9002` は、PC-88VA の μPD9002 が Z80 互換モードで見せる
**命令とフラグ**を再現する。ネイティブの V30 モードやモード遷移は含まない。

- フラグ規則 R1〜R11（vaeg の実機測定）:
  - F のビット 5/3 は常に 0（POP AF・EX AF,AF' のあとも保存しない）。
  - AND と BIT は H=0。
  - RLCA/RRCA/RLA/RRA は H/N を保存。
  - LDI/LDD/LDIR/LDDR は H/N を保存。
  - ADD HL,rr / ADD IX,rr / ADD IY,rr は H を保存。
  - ADC/SBC HL,rr の H はビット 3 からの桁上がり/借り。
  - CPL はフラグを変えない。SCF は C だけ、CCF は C の反転だけ。
  - DAA は元の A で判定し、P/V は符号付きあふれ、N は保存。上位補正は
    C=1、H=0 で A>99h、H=1 で A>9Fh。
- 非公式命令（R12〜R19）:
  - DD CB / FD CB の BIT/RES/SET で z≠6 は、メモリではなくレジスタを相手にする。
    回転・シフトは Z80 と同じくメモリを操作してレジスタにも写す。
  - 未定義 ED 00〜3Fh、74h/75h/77h は、ネイティブ側ページ 0 の IVT から
    C と C+1 の 2 バイトを読んで BC/DE/HL/SP に入れる。
    `cpu_z80_set_native_rd` で読む関数を結ぶ（未設定なら FFh）。
  - ED 4Ch は RETN。ED 64h/65h は RRD + (HL+1) の下位ニブル、
    ED 6Ch/6Dh は RLD + (HL+1) の 3 ニブル版。
  - ED 7Ch/7Dh/7Fh、80h〜9Fh、A4h〜A7h は 1 ワードの LDI。
    ED ADh〜AFh、B4h〜B7h は BC=0 まで繰り返すワード LDIR。
  - ED BCh〜ECh は 1 バイトのオペランドを読む 3 バイト NOP。
    ED FEh/FFh は 2 バイト NOP。
- **制限**:
  - ネイティブ V30 モード、`BRKEM`/`BRKEM2`/`CALLN`/`RETEM`、PS/DS0 の
    セグメント、ネイティブ SP と互換モード BP の分離は未実装。`cpu8086.c` の
    V30 側との接続は別の仕事。
  - HALT/スタンバイの「互換モードから入ったときの INT の戻り先」、
    IM 0/1/2・I レジスタ・IFF の実機での有無は未確認。
  - ED 54h/55h/5Ch/5Dh/ACh/EEh〜FCh の「互換モードを抜ける/停止する」は
    ここでは NOP にしている。
  - クロック数は Z80 の T ステートのまま（互換モードは実機では約 1.35 倍遅い）。
- **未確認**: 実機 PC-88VA/VA2 での動作、ZEXDOC/ZEXALL、CP/M 実プログラム。

### 確かめ（2026-12-15 追記）

- `scripts/test_cpu_z80_unit.py`（ASan + UBSan + `-Wall -Wextra -Werror`）:
  **134 OK / 0 NG**。ページ表あり・関数だけの両方で、上記のモデル差
  （U880 の OUTI、Z180 の拡張命令・トラップ・DAA、R800 の SLL/MULUB/MULUW/
  DDCB NOP、μPD9002 の R1〜R19 代表）を確認した。
- Zilog NMOS の SingleStepTests/z80 照合は、この変更のあとも
  **代表セット 0 opcodes NG**（`scripts/test_cpu_z80.py`）。
- `cppcheck --check-level=exhaustive --enable=warning,style,performance,portability`
  で `cpu_z80.c` 指摘 **0 件**。
