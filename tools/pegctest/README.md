# PEGCTEST.COM — pc98emu の PEGC 256色を試す DOS プログラム

2026-12-08。FreeDOS(98) 上で **PEGC の 256色（パックト/プレーン）** を描いて、
`pc98emu` のバンク窓・パレット・プレーン ROP を端から端まで確かめる小さな `.COM`。
Windows 3.1 用の PEGC ドライバが無いため、DOS から直接 PEGC を叩く。

## 使い方

```sh
# 組み立て
nasm -f bin -o PEGCTEST.COM tools/pegctest/pegctest.asm

# FreeDOS(98) のイメージのコピーに足す
python3 tools/pegctest/add_fat12.py \
  build_tools/pc98/fd98_2hd.img \
  build/pegctest/fd98_pegctest.img \
  PEGCTEST.COM PEGCTEST.COM
```

FreeDOS で `PEGCTEST` を実行すると、キーを押すたびに次の順で表示する。

1. パックトピクセル、2画面（バンク 0..7 に 8 色の帯）
2. プレーン、2画面（ページ 0 を 0x2A = 黄で塗る）
3. パックトピクセル、1画面（バンク 0..9 に 10 色の帯）
4. テキストモードへ戻る

引数で自動モードになる（キー待ちせず、そのままループする）。

| 引数 | 内容 |
|---|---|
| `PEGCTEST 1` | パックト 2画面 |
| `PEGCTEST 2` | プレーン 2画面 |
| `PEGCTEST 3` | パックト 1画面 |
| `PEGCTEST 4` | 表示レジスタの読み返し（43 項目）。結果を `PEGCREG.TXT` に書く |
| `PEGCTEST 5` | 表示 OFF（`0x68=0x0E`）のままキー待ち。目視用 |

## ホストでの自動試験

`scripts/test_pegc.py` が次をまとめて行う。

- `nasm` で `PEGCTEST.COM` を作る。
- `fd98_2hd.img` のコピーに `add_fat12.py` で足す。
- `scripts/host_cpu/run_pc98.c` のランナーで FreeDOS を起動し、
  `PEGCTEST 1/2/3` を走らせる（キーはランナーが送る）。
- ランナーが `pc->pegc_fb[0]` を P6 PPM で書き出すので、色を確かめる。
- モード 4 用に `AUTOEXEC.BAT` を `PEGCTEST 4` に差し替えたイメージを作り、
  起動後に書かれた `PEGCREG.TXT` を読み出して 43 項目を照らし合わせる。

2026-12-08 の結果: **62 pass, 0 fail**（PPM 17 + ヘッダ・行数 2 + レジスタ 43）。

## 実機での確認（2026-12-08）

RP2350B の sgnano（α4、A: は exFAT）で、`pc98emu.sgx` を `RBRUN` から
走らせて確かめた。

1. `A:/pc98emu/pc98emu_pegreg.sgx` と `fd98_pegreg.img` を `scripts/zm.py put` で置く。
2. `RBRUN A:/pc98emu/pc98emu_pegreg.sgx<TAB>A:/pc98emu/fd98_pegreg.img` を送る。
3. `AUTOEXEC.BAT` が `PEGCTEST 4` を自動で走らせ、`PEGCREG.TXT` を書く。
4. 50 秒待って F12 で `pc98emu` を終了し、`scripts/zm.py get` で
   `fd98_pegreg.img` を吸い出して `PEGCREG.TXT` を読む。

結果: **43/43** が期待値と一致。`pc98emu_pegreg.sgx` は 179,508 B、
終了は `code 0`（52.197 秒）。PSRAM が足りず framebuffer は 2 ページだけ
確保されたが、PEGC のページ 0/1 は使えて試験は通った。

表示 OFF の目視用には、`AUTOEXEC.BAT` を `PEGCTEST 5` にしたイメージで
実機を 19.605 秒動かし、キーを送って `0x0F` に戻したあと `code 0` を確認した。
画面が実際に黒くなることは目視未確認（見ていれば確認できる）。

- パックト 2画面: 8 色の帯（バンク 0..7）と、下 80 行の黒。
- プレーン 2画面: ページ 0 が 0x2A（黄）、下 80 行は黒。
- パックト 1画面: バンク 0..9 の帯、640×480。

## 注意

- リニア FB `0xF00000`（1MB 以上）は real mode では触れないので、このプログラムは
  **バンク窓 `0xA8000`** だけを使う。リニア FB はホスト試験
  （`scripts/host_cpu/test_pc98emu.c`）で確かめている。
- `PEGCTEST 4` は `PEGCREG.TXT` をカレントドライブに作る。`AUTOEXEC.BAT` を
  差し替えるときは `add_fat12.py --replace` を使う（元のイメージは変えない）。
- パックトの 8 バンクは 256KB（640×400）より 6,144 バイト多いので、生の FB では
  400 行の下に 9.6 行ぶんはみ出す。`pc98emu` の表示は 400 ライン（`0x9A8=0`）の
  とき下 80 行を黒で上書きする。PPM は生の FB なので、はみ出しが見えることがある。
- プレーンは 16bit = 16 ピクセル。`E0104` のプレーンマスク、`E0108` の ROP、
  `E010C` のピクセルマスク、`E0114` の色、`E0120..` のパターン（1 パレット x 32）を使う。
  このプログラムは `E0110=16`（1 ワード = 16 ピクセル）、`E0112/E0113=0` で塗る。
