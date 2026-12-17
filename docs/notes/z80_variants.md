# Z80 の系統ごとの違い（パッチ 2 の Z80 コアのための下調べ、2026-12-13）

パッチ 2 で CP/M・MSX-DOS などを動かす Z80 コアを作る前に、ザイログの本家だけでなく、
各社のセカンドソース・互換チップ・R800 の違いを Web で調べた。
**ここにあるのは公開資料と有志の実機テストのまとめで、まだ自分では確かめていない。**
資料どうしで食い違う点は、そのまま「食い違い」として残した。

## 1. まとめ（コアの作りへの影響）

- 違いはほぼ **非公式（undocumented）の部分** に集中している。公式の命令と公式のフラグは、
  どの Z80 系でも同じと見てよい（Z180 の 3 命令と R800 は例外。下を参照）。
- CP/M・MSX-DOS の普通のプログラムは非公式のフラグ（ビット 3 / 5）に頼らないので、
  **既定は Zilog NMOS に合わせ、違いは「モデル」の切り替え** にするのがよい。
  切り替えたい点は次のとおり:
  1. SCF / CCF のビット 3 / 5（Q の扱い）
  2. `OUT (C),0` が出す値（0 か FF）
  3. `LD A,I` / `LD A,R` の P/V（割り込みを受けたときの不具合の有無）
  4. OUTI などのキャリー（U880 系）
  5. 非公式の命令の有無（SLL、IX/IY の半分、DD CB の写し、ED の空き）と、無いときの動き
     （NOP、別の命令、TRAP）
  6. 追加の命令（R800 の MULUB / MULUW、Z180 の MLT など）
  7. クロック数の数え方（R800 はまったく別）
- 確かめ方: 命令を 1 つずつ実行して答えと比べる公開の検査データ（`scripts/host_cpu/` の
  ss8086 / ss6502 と同じ形式のもの）と、ZEXDOC / ZEXALL。R800 は ZEXALL のビット 3 / 5 で
  落ちるのが正しい動き。

## 2. Zilog の NMOS と CMOS、セカンドソース

| 項目 | 内容 | 確かさ |
|---|---|---|
| SCF / CCF のビット 3 / 5 | Zilog NMOS は「直前の命令がフラグを書いたか」で変わる（Q のモデル: 書いた直後は A から写し、書かなかった後は A と OR）。 | 複数の資料が一致 |
| 同、NEC NMOS（μPD780C / 780C-1） | 「A から写すだけ」「Zilog とほぼ同じだが A=0 のとき不安定」「ビット 5 だけ不明な AND」と資料が割れている。 | 食い違い |
| 同、CMOS（ST、NEC、東芝） | 多くの CMOS は NMOS と違い、チップによって結果が不安定（同じ条件でもばらつく）。東芝と NEC の CMOS は ZEXALL の daa/cpl/scf/ccf で落ち、Zilog の CMOS は通るという報告あり。Sharp LH5080A はほかの CMOS とも違うという報告あり。 | 有志の実機テスト |
| `OUT (C),0`（ED 71） | NMOS は 0、CMOS は FF を出す。 | 複数の資料が一致 |
| `LD A,I` / `LD A,R` の P/V | NMOS は、この命令の最中に割り込みを受けると、リセット後の IFF2（0）を P/V に入れてしまう。CMOS では直っているとされるが、ST の CMOS でもこの不具合があったという報告がある。 | おおむね一致、例外あり |
| BIT n,(HL) のビット 3 / 5 | 内部の MEMPTR（WZ）の上位から来る。Zilog と NEC で同じという報告。 | 有志の実機テスト |
| ブロック命令の繰り返し中のビット 3 / 5 | LDIR などで繰り返すとき、ビット 3 / 5 が PC の値から入る。INIR / OTIR などは H と P/V も別の式。 | 2018 年以降の解析 |
| Mostek MK3880、SGS Z8400、Sharp LH0080、Goldstar | 公式の動きは同じ。非公式の部分の資料はほとんど見つからなかった（SGS / Sharp は Zilog NMOS と同じ SCF/CCF とする実装がある）。 | 不明 |

## 3. 東側の互換チップ

| チップ | 違い |
|---|---|
| U880（東ドイツ）、T34VM1 / КР1858ВМ1（ソ連） | Zilog とほぼ同じ。違いは **OUTI（などブロック出力）のあとのキャリー** だけとされる。正確な式は未確認（floooh/chips の U880 の実装に入っているらしい）。 |
| КР1858ВМ3（ソ連の CMOS） | HALT の扱いが違う。HALT 中はメモリのリフレッシュも R の増加もしない。割り込み禁止中でも HALT でき、割り込みが来るとすぐ HALT を抜ける。 |

## 4. R800（ASCII、MSX turbo R）

**癖が多い。Z80 の非公式の部分はほぼ全部ちがう。** MSX のための切り替えモデルとして別に持つ。

- **追加の命令**
  - `MULUB A,r`（ED C1 / C9 / D1 / D9 / E1 / E9 / F9）: A × r を HL へ。公式の資料は B〜E だけ
    だが、A / H / L でも正しく動くという実機テストがある。ED F1（(HL) の位置）は MULUB A,A と同じ結果。
  - `MULUW HL,rr`（ED C3 = BC、ED F3 = SP）: HL × rr の 32 ビットを DE:HL へ（DE が上位）。
    ED D3（DE）と ED E3（HL）は正しい積にならないという実機テストがある（公式の資料は動くとしている）。
  - フラグ: S=0、Z=結果が 0、P/V=0、C=結果が 8 ビット（MULUW は 16 ビット）に収まらない、H と N はそのまま。
  - クロック: MULUB 14、MULUW 36（R800 のクロックで。待ちは別）。
  - `IN F,(C)`（ED 70）を公式の命令にしている。
- **Z80 の非公式の命令**
  - IXh / IXl / IYh / IYl は公式の命令として使える。
  - SLL（CB 30〜37）は **SLA と同じ**（ビット 0 に 0 が入る）。Z80 は 1 が入る。
  - DD CB / FD CB の「結果をレジスタにも写す」形は、4 バイトで何もしない。
  - DD / FD の付く意味の無い組み合わせ（Z80 では後ろの命令をそのまま実行する）は、2 バイトで何もしない。
  - ED の空きは多くが 2 バイトの NOP。NEG / RETN / IM の別名も NOP になるとする実機テストがある。
  - いくつかの ED の空きは奇妙な動きをする（ED 6B は HL に 6B6B を入れる、ED 71 は 5 バイトで DE を書く、など）。
    この一覧は 1 人の実機テストで、書き誤りらしい点もある。
- **フラグのビット 3 / 5**: Z80 と値が違い、ZEXALL で落ちる。どの命令でどう違うかは資料が無い。
- **クロック**: 7.16 MHz。同じ 256 バイトのページの中なら命令の読み込みが速く、単純な命令は 1 クロック。
  ページをまたぐと 1 クロック増える。例（Z80 / R800）: `LD A,B` 5 / 1、`ADD HL,DE` 12 / 1、
  `CALL` 18 / 6、`LDIR` 23 / 7（MSX の Z80 は M1 ごとに 1 待ちが入る数え方）。
  リフレッシュによる停止の間隔は資料が食い違う。
- **わからないこと**: R レジスタの増え方、割り込み（資料には 4 つのモードと 7 段の優先度があるが中身が無い）、
  HALT、NMI、DAA、I/O の待ち。MAME の R800 も、ビット 3 / 5、ページの待ち、リフレッシュ、割り込みの段は未実装。

## 5. Z80 の上位・派生の CPU

| CPU | Z80 のプログラムとの違い |
|---|---|
| 日立 HD64180 / Zilog Z180 | 新しい命令（MLT、TST、IN0 / OUT0、OTIM / OTDM、SLP など）。**非公式の命令（IX の半分など）は「不正な命令」として TRAP し、0 番地へ飛ぶ**。Zilog の Q&A によると、公式の命令でも 3 つが違う（DEC のあとの DAA、RLD / RRD のあとのフラグなど）。R はリフレッシュと関係なく M1 を数える。 |
| Zilog Z280 | CB 30〜37 を TSET（テストしてセット）に使う。そのため SLL は無い。 |
| Zilog Z380 | Z80 / Z180 の公式の命令とは互換。意味の無い命令は TRAP する。 |
| eZ80 | IX / IY の半分を公式の命令にしている。SLL などが使えるかは未確認。 |
| NSC800（National）、KC80（川崎）、東芝 TMPZ84C015 | 調べきれていない。NSC800 は 8085 型のバスの Z80 互換。 |
| Rabbit 2000 系 | Z80 を元にしているが、命令コードの互換は無い（別物として扱う）。 |

## 5a. NEC μPD9002（PC-88VA）の Z80 互換モード

V30 系の CPU に、V30 の 8080 モードを Z80 の命令に広げた互換モードが入っている。
**Z80 チップではなく V30 の機能なので、x86 の側（`apps/lib/cpu/cpu8086.c` の V30 の 8080 モードの隣）に
載せる**（2026-12-13 ユーザーと相談）。資料は有志（vaeg、suzukiplan/z80）が PC-88VA / VA2 の実機で
測ったもので、ZEXDOC / ZEXALL の全 67 組が実機と一致したという報告。

- **入り方と出方**: 今の V30 の 8080 モードと同じ。MD フラグ（PSW のビット 15）が 0 の間が互換モード。
  ネイティブ側の `BRKEM imm8`（0F FF）で入り、互換モード側の `RETEM`（ED FD）で戻る。
  互換モード側から `CALLN imm8`（ED ED）でネイティブの処理を呼び、`RETI` で戻る。
  `BRKEM2` / `BRKFEM`（0F FE）という命令もあるが、中身は未確認。
- **割り込み**: 互換モードで受けた割り込みはネイティブ側で処理し、`RETI` で互換モードに戻る
  （V30 の資料による。実機では未確認）。Z80 の IM 0 / 1 / 2・I・IFF2 の有無は不明。
- **メモリ**: 命令は PS:PC、データは DS0、スタックは DS0:BP（8080 モードと同じ）。
  IX / IY は SI / DI と同じ場所らしい（実機のレジスタの写しから。未確定）。裏レジスタ（AF' など）は
  ネイティブ側から見えない 8 バイトに置かれる。
- **フラグ（実機で測った規則）**: Zilog と大きく違い、8080 / V30 の流儀に近い。
  - ビット 3 / 5 は常に 0（POP AF や EX AF,AF' のあとも）。
  - AND と BIT は H=0（Zilog は 1）。
  - RLCA などの 4 つと、LDI などのブロック転送は H と N を変えない。
  - ADD HL,rr は H を変えない。ADC / SBC HL,rr の H はビット 3 からの桁上がり（Zilog はビット 11）。
  - CPL はフラグを変えない。SCF は C だけ、CCF は C の反転だけ。
  - DAA は元の A で判定し、P/V は偶奇ではなく符号付きのあふれ、N は変えない。
  - DD CB / FD CB の非公式の形は、メモリではなくレジスタを相手にする（BIT・RES・SET）。
  - ED の空きは奇妙な動きが多い（ED 4C は RETN、ワードを写す命令になるもの、機械が止まるものなど）。
- **クロック**: 互換モードは Z80 のクロック数より遅い（分岐・メモリ・CALL/RET で約 1.35 倍）。
  vaeg が実機の写真から合わせた値がある（BRKEM / CALLN 47、RETEM 37 など）。

**NEC の CMOS の Z80（μPD70008 など）と同じかどうか**: 別物の可能性が高いが、確定ではない。
- vaeg の資料名などにある「upd70008」は、そのプロジェクトが互換モードに付けた呼び名で、
  μPD70008 と同じだと測ったものではない。μPD70008（や μPD780）を実機で測った結果は、読んだ資料に無い。
- μPD9002 の互換モードは、公式のフラグを見る ZEXDOC でも 67 組中 12 組で落ちる
  （AND・BIT の H、LDI 系と RLCA 系の H と N、DAA / CPL / SCF / CCF）。ZEXALL は 32 組で落ちる。
  Z80 として売られた μPD70008 が公式のフラグでこれだけ違うとは考えにくい。NEC の CMOS の Z80 について
  見つかった報告は「ZEXALL の daa/cpl/scf/ccf の組で落ちる」程度。
- μPD9002 の規則は、V30 の 8080 モードのフラグの作りをそのまま Z80 に広げたものと考えると説明がつく。
- 【推測、2026-12-13】さらに言えば、Z80 の命令を V30 の x86 の演算回路で実行していると見ると、
  ほぼ全部の規則が x86 の命令の動きと一致する（8080 とは AND の補助キャリーが合わない）:
  ビット 3 / 5 = x86 FLAGS の固定 0、CPL = `NOT`（フラグ不変）、SCF / CCF = `STC` / `CMC`、
  RLCA 系 = `ROL` 系（CF だけ）、LDI 系 = `MOVSB`（フラグ不変）、ADC / SBC HL = 16 ビットの
  `ADC` / `SBB`（AF はビット 3 から）、AND の H=0 = x86 の `AND` の AF（未定義、V30 では 0 か）、
  DAA の P/V = OF の位置にあふれ。`cpu8086.c` に載せるときは、x86 側のフラグの計算を使い回すと
  実機に近づく見込み。実機の結果（ZEX の組の値、DAA などの全通り）と比べて確かめる。
- 確かめるには、μPD70008 の実機で ZEXDOC / ZEXALL を回した結果が要る。

**Z80 コアの側で NEC について気にすること**: NEC の Z80 チップ（NMOS の μPD780、CMOS の μPD70008）で
**欠けている命令の報告は見つからなかった**。違いはフラグ（SCF / CCF のビット 3 / 5）と、CMOS の
`OUT (C),0`、`LD A,I` の不具合の有無で、2 章のモデルの切り替えで扱う。

資料: [suzukiplan/z80 PR 61（μPD9002 のフラグの規則）](https://github.com/suzukiplan/z80/pull/61)、
[suzukiplan/z80](https://github.com/suzukiplan/z80)、
[vaeg issue 62（互換モードのクロックの実測）](https://github.com/nakatamaho/vaeg/issues/62)、
[vaeg: μPD9002 の互換モードの資料](https://github.com/nakatamaho/vaeg/blob/HEAD/docs/modernization/upd9002-upd70008-mode.md)、
[vaeg: ZEX の実機の結果](https://github.com/nakatamaho/vaeg/blob/HEAD/docs/modernization/uPD9002-zex-results.md)

## 6. 資料

- R800: [MSX Wiki: R800 Programming](https://www.msx.org/wiki/R800_Programming)、
  [MSX Wiki: ASCII R800](https://www.msx.org/wiki/ASCII_R800)、
  [MSX.org: Uncovering the R800](https://www.msx.org/forum/msx-talk/development/uncovering-the-r800)、
  [MAME PR 12530（R800）](https://github.com/mamedev/mame/pull/12530)、
  [Sunrise Special の R800 の記事](https://github.com/sndpl/msx-docs/blob/master/sunrise_special/1/r800.md)、
  [Wikipedia: R800](https://en.wikipedia.org/wiki/R800)
- 各社の違い: [Sinclair Wiki: Z80](https://sinclair.wiki.zxnet.co.uk/wiki/Z80)、
  [redcode/Z80（モデルの切り替えがある実装）](https://github.com/redcode/Z80)、
  [Z80_XCF_Flavor issue 2（SCF/CCF の実機の結果）](https://github.com/redcode/Z80_XCF_Flavor/issues/2)、
  [suzukiplan/z80 PR 68（μPD780C-1）](https://github.com/suzukiplan/z80/pull/68)、
  [z80-from-schematics の調査メモ](https://github.com/rejunity/z80-from-schematics/blob/main/docs/research-notes.md)、
  [World of Spectrum: SCF/CCF の発見](https://worldofspectrum.org/forums/discussion/41704)、
  [Wikipedia: Zilog Z80](https://en.wikipedia.org/wiki/Zilog_Z80)
- U880: [u880 crate（floooh/chips の移植）](https://docs.rs/crate/u880/0.1.1)
- Z180 ほか: [Zilog Z180 Q&A](https://www.zilog.com/docs/z180/appnotes/z180qa.pdf)、
  [Wikipedia: HD64180](https://en.wikipedia.org/wiki/Hitachi_HD64180)、
  [Zilog Z380 User Manual](https://www.zilog.com/docs/serial/z380um.pdf)、
  [GNU as: Z80 Opcodes](https://sourceware.org/binutils/docs/as/Z80-Opcodes.html)、
  [Z280 Instruction Set Analysis](https://buymeacoffee.com/tni.nl/z280-instruction-set-analysis?l=es)、
  [CPCWiki: Z80 undocumented opcodes](https://www.cpcwiki.eu/index.php/Z80_-_undocumented_opcodes)

## 7. 次に読むもの（まだ読んでいない一次資料）

- Zilog の Z80 Family Q&A（LD A,I の不具合）と Z180 Q&A の本文
- R800 Technical Handbook / User's Manual（割り込み、R、HALT）
- Grauw の R800 のクロックの表と測定の道具
- floooh/chips の U880 の実装（OUTI のキャリーの式）
- redcode の Z80-XCF-Flavor の実機の結果の表
- 「The Undocumented Z80 Documented」（Sean Young）と MEMPTR の資料


## 2026-12-15 実装状況（追記）

ユーザーの指示で、このノートの系統差のうち **U880 / Z180・HD64180 / R800 /
NEC μPD9002** を `apps/lib/cpu/cpu_z80.c` にモデルとして入れた。
Z280 / Z380 / eZ80 は今回の対象外。実装した内容・制限・確かめた数字は
`docs/notes/cpu_z80.md` の「2026-12-15 系統差の追加」にまとめた。

- 既定は Zilog NMOS のまま。`CPU_Z80_MODEL_CMOS` / `U880` / `Z180` /
  `R800` / `UPD9002` を切り替える。
- Z180 は非公式命令を 0 番地トラップにし、`trapped` / `trap_len` を持つ。
- μPD9002 は Z80 互換モードの命令・フラグ（R1〜R19）だけで、ネイティブ V30
  モードとモード遷移はまだ `cpu8086.c` 側に接続していない。
