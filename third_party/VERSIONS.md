# third_party の版（2026-10-11、SPEC_mruby.md）

| 部品 | 取得元 | 版 |
|---|---|---|
| mrubyc | https://github.com/mrubyc/mrubyc | tag `release4.0.0`（434bccd）。`src/_autogen_*.h` は `make` で生成したもの（ホストの Ruby 3.0.2） |
| mruby-compiler2 | https://github.com/picoruby/mruby-compiler2 | `e5691e71cf1cf811ba301022375cb1de0d13caf4`（2026-10-10） |
| doomgeneric | — | **2026-11-17 に別のリポジトリ https://github.com/antarcticlion/sgnano_doomgeneric へ移した**（そちらの `third_party/doomgeneric`）。ここには無い |
| LAME | — | **2026-11-17 に別のリポジトリ https://github.com/antarcticlion/sgnano_wav2mp3 へ移した**（3.100、LGPL。そちらの `third_party/lame`）。ここには無い |
| prism | https://github.com/ruby/prism | `c0e37816e97e23e92524a4070e1b99a4025bc63f`（v1.9.0、mruby-compiler2 のサブモジュールが指す版）。`src/node.c` などは `ruby templates/template.rb` の生成物 |
| micropython | https://github.com/micropython/micropython | tag `v1.29.0`（2f140dd831）。`py/`・`extmod/`・`shared/`・`tools/` だけ取り込む（ports は使わない）。MIT |
| mruby-onig-regexp | https://github.com/mattn/mruby-onig-regexp | master（2026-10-28 取得）。同梱の Onigmo 6.2.0 に Ruby 2026-10-23 のセキュリティ修正（CVE-2026-89078 / 93577 / 97229 / 110264）を当てた tarball。`third_party/mruby-onig-regexp/README.sgnano` |
| miniz | https://github.com/richgel999/miniz | 3.1.2（sgnano_povray の third_party/miniz から、2026-11-07）。inflate（`miniz_tinfl.c`）: VGMPLAY.SGX・ファームの `.vgz`（gzip）の展開。deflate（`miniz_tdef.c`、2026-11-14 に同じ所から）: SMF2VGM.SGX の `.vgz` の書き出し（ファームには入れない）。見出しは `miniz.h` が取り込むので一揃い。MIT（`third_party/miniz/LICENSE`） |
| lzma（LZMA SDK） | https://www.7-zip.org/sdk.html | 26.06（2026-11-17）。LZMA / LZMA2 / xz / 7z の伸張と LZMA の圧縮（ファームの圧縮の層）。パブリックドメイン（`third_party/lzma/DOC/lzma-sdk.txt`、`third_party/lzma/UPSTREAM.md`） |
| bzip2 | https://sourceware.org/bzip2/ | 1.0.8（2026-11-17）。bzip2 の伸張と圧縮（ファームの圧縮の層）。bzip2 のライセンス（BSD 系、`third_party/bzip2/LICENSE`、`third_party/bzip2/UPSTREAM.md`） |
| stb（stb_image / stb_image_write / stb_truetype） | https://github.com/nothings/stb | stb_image v2.30（`f58f558c120e9b32c217290b80bad1a0729fbb2c`）・stb_image_write v1.19（2026-12-05）・stb_truetype v1.28（2026-12-01）。public domain / MIT（`third_party/stb/LICENSE`、`UPSTREAM.md`・`UPSTREAM_TRUETYPE.md`） |
| libwebp | https://github.com/webmproject/libwebp | v1.5.0（2026-12-05）。BSD-3-Clause + Google 特許許諾（`third_party/libwebp/COPYING`・`PATENTS`・`UPSTREAM.md`） |
| dhrystone | netlib `dhry-c`（buildroot の dhrystone パッケージと同じ。2026-11-20） | Dhrystone 2.1。書かれた使用許諾は無い（`third_party/dhrystone/UPSTREAM.md`）。cpubench.sgx 用（ファームには入れない） |
| linpack | https://netlib.org/benchmark/linpackc.new（2026-11-20） | Linpack C 版（Bonnie Toy 移植ほか）。書かれた使用許諾は無い（`third_party/linpack/UPSTREAM.md`）。cpubench.sgx 用（ファームには入れない） |
| ymfm | https://github.com/aaronsgiles/ymfm | `81aec25ccbb98f4873a255f7551ac4dadac59b4a`（2026-07-27）。サブプロジェクト sgnano-audio の `third_party/ymfm`（ヒープなしの手直し 2 つ）から 2026-11-08 に写した。VGM の再生の YM2203 / YM2151 / YM2149 / YM2612 / YM2610/B / YM2608 / YM3526 / YM3812 / YMF262。sgnano での手直しは `third_party/ymfm/UPSTREAM.md`。BSD-3（`third_party/ymfm/LICENSE`） |
| libvgm | https://github.com/ValleyBell/libvgm | `c5c03a2c2514d38d2ab7b7e8dbd021af0b8292cb`（2026-11-04 取得）。VGM の MSM5205 / C140 / C352 / FDS / HuC6280 / K051649 / K054539 / OKIM6295 の core を `src/audio/music/vgm_pcm.c` / `vgm_extra.c` / `vgm_extra2.c` へ写した。BSD-3（`third_party/libvgm/LICENSE`） |
| Tetorica OPNA rhythm sounds | https://github.com/kyorohiro/hello_ymfm_wasm/tree/main/assets/opna-rhythm | 2026-11-12 取得。YM2608 の ADPCM-A リズム ROM の代替（8,192 バイト、合成で作ったもの。Yamaha の純正 ROM ではない）。SHA-256 `c33441f88d712f2864a33a962a88ae5800d2c5a5df418a8a345f2532cecb7704`。BSD-3-Clause（`third_party/opna-rhythm/LICENSE`）。ヘッダへの埋め込みは `scripts/embed_ym2608_rhythm.py` |
| mruby-json | https://github.com/mattn/mruby-json | `b9871a463a1c7b7c81a3100aa128a17539ad7e53`（2026-09-23）。MIT。sgnano: parson の malloc/free を mrb_malloc/mrb_free に、`MRB_DISABLE_STDIO` でファイル入出力を外す（`third_party/mruby-json/README.sgnano`） |

ライセンス: mrubyc は BSD-3-Clause（`mrubyc/LICENSE`）、mruby-compiler2 は MIT、prism は MIT（各 `LICENSE*`）。
mruby-onig-regexp は MIT、Onigmo は BSD（tarball 内の `COPYING`）。mruby-json は MIT（`third_party/mruby-json/LICENSE`）。MicroPython は MIT（`third_party/micropython/LICENSE`）。
Tetorica OPNA rhythm sounds は BSD-3-Clause（`third_party/opna-rhythm/LICENSE`。著作権表示をバイナリにも残す）。
libvgm は BSD-3-Clause（`third_party/libvgm/LICENSE`。MSM5205 / C140 / C352 / FDS / HuC6280 / K051649 / K054539 / OKIM6295）。

## こちらで手を入れたところ（印は `sgnano:`）
（取り込み直すときに当て直す）
- `mrubyc/src/symbol.c` `symbol.h`: `MRBC_SYMBOL_TABLE_EXTERNAL` のとき、記号の表（`sym_index`）を配列でなくポインタにし、`mrbc_symbol_set_table()` で
  埋め込み側が渡す（PSRAM に置くため。記号 1024 個で約 12KB）。`mrbc_cleanup_symbol()` の消す大きさを `MAX_SYMBOLS_COUNT` から求める
- `mrubyc/src/UnicodeData.txt` は生成にしか使わないので取り込んでいない（2.1MB）
- `mrubyc/src/rrt0.c`: `mrbc_run()` の1区切り（タスクの timeslice が終わって `mrbc_vm_run` から戻ったところ）で `MRBC_HAL_AFTER_SLICE()` を呼ぶ（HAL が定義したときだけ）。
  埋め込み側がアプリのループへ譲るため
- `mrubyc/src/rrt0.c`: `mrbc_tick()` と、そこから呼ぶ `q_insert_task()` `q_delete_task()` に `MRBC_TICK_ATTR`（既定は空）。tick の割り込みで走るので、HAL が RAM に置く印を付ける
- `prism/src/prism.c`: `pm_binding_powers` に `const`（読むだけの表。SRAM の `.data` に 660 B 入っていた）
- 取り込んだソースだけに `-Dstrtod=rb_strtod` などを付けて、libc の関数を `src/ruby/rblibc.c` へ向けている（ソースは変えない。CMakeLists.txt）:
  `strtod` `strtof` `strtol` `strtoul` `atol` `atoi` `abort` `fprintf` `fputs` `localeconv` `__errno` `_impure_ptr`（stderr）
- 【2026-11-17】以下の doomgeneric の手直しの記録は、doomgeneric ごと sgnano_doomgeneric へ移した（そちらの `third_party/README.md` が元）。残しておくのは経緯のため
- `doomgeneric/i_system.c`（2026-10-24）: `SGNANO` のとき、`I_ZoneBase()` のゾーンを `DG_ZoneBase()`（src/doom/dg_main.c、PSRAM）から取る（`AutoAllocMemory` の malloc を使わない）
- doomgeneric の取り込んだソースだけに `-include src/doom/dg_port.h` と `-Dsnd_channels=dg_snd_channels`（sgnano の sndmgr とぶつかる）を付けている（CMakeLists.txt）。
  `dg_port.h` が stdio・malloc・exit・sscanf・atoi などを `src/doom/dg_sys.c` へ向ける。`doomgeneric.c`・`i_video.c` は組まない（`src/doom/dg_main.c`・`dg_video.c` が代わり）

