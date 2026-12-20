# iconv（FreeBSD libc iconv / Citrus Project 由来）

## 2026-12-18 iconv コマンド・SGX SDK ライブラリ・sgcc 内蔵 `<iconv.h>`

ユーザー指示: FreeBSD 由来の iconv を、`A:/bin/iconv.sgx`（当初 `S:/bin/iconv.sgx`、2026-12-18 に移した）のシェルコマンドと C ライブラリ
（`sdk/sgx/` と sgcc の内蔵 `<iconv.h>`）の両方で使えるようにする。GNU libiconv は使わない。
FreeBSD の各ファイルの著作権表示を残し、公開 `LICENSE`・`LICENSES/`・本体のクレジットに
BSD の表記を入れる。

### 作ったもの

- `sdk/sgx/sgx_iconv.c`: POSIX iconv の実装（`iconv_open` / `iconv` / `iconv_close`）。
  FreeBSD src の `lib/libc/iconv`（NetBSD の Citrus Project 由来）と `lib/libiconv_modules`
  の UTF8 / MSKanji / EUC / ISO2022 / UTF1632、`share/i18n/csmapper/JIS` の変換表を元にした。
  対応する文字コードは **UTF-8・ASCII・Shift_JIS・ISO-2022-JP・EUC-JP・UTF-16LE・UTF-16BE**。
  名前は大文字・小文字と `-` `_` を無視し、`UTF8` / `SJIS` / `EUCJP` などの別名も受ける。
- `sdk/sgx/include/iconv.h`: 公開ヘッダ。
- `sdk/sgx/iconv_tables.inc`: `scripts/gen_iconv_tables.py` が FreeBSD の 6 本の `.src`
  （JIS X 0208:1990 / 1978 と JIS X 0212 の順・逆）から作る生成物。94x94 の行桁の差分を
  可変長整数（zigzag varint）で詰め、base64 の文字列配列にしたもの。**生の `.src` は入れない**
  （Unicode, Inc. の再配布の条件があるため）。生成元の sha256 はスクリプトに固定し、
  ネットから取得したファイルを照合する。
- `sdk/sgx/ICONV_LICENSES.txt`: FreeBSD の各ファイルの著作権表示と BSD-2-Clause /
  BSD-3-Clause の条件、変換表の出所（Unicode, Inc. の告知）。
- `apps/iconv/iconv.c`: `A:/bin/iconv.sgx` のシェルコマンド。標準入出力・複数ファイル・
  `-f`/`-t`（`--from-code`/`--to-code`）・`-c`・`-s`/`--silent`・`-l`/`--list`・`-h`/`--help`。
  出力は `term_write`、エラーは `term_write_err` へ。ファイル入力は PSRAM に 4MB まで、
  標準入力は `stdin_read` から読む。
- `apps/sgcc/sgcc_pp.c` と `apps/sgcc/sgcc_iconv.inc`、`scripts/gen_sgcc_iconv.py`:
  sgcc の内蔵 `<iconv.h>`。M33（`__arm__ && __thumb2__`）では `sgx_iconv.c` と変換表を
  `static` のヘッダ内実装として埋め込み、x86 / 6502 / z80 / 68000 では宣言だけを返す。
  sgcc の `<errno.h>` に `E2BIG`（7）と `EBADF`（9）を足した。
- `scripts/test_iconv.py`・`scripts/host_iconv/test_iconv.c`: ホスト試験（`scripts/test_all.sh` に追加）。
- `scripts/gen_iconv_tables.py`: 変換表の生成。

### 変換の決まり

- `iconv()` は POSIX 寄り。不正・変換できない入力は `EILSEQ`、入力が途中で終わった場合は
  `EINVAL`、出力の置き場が足りない場合は `E2BIG` を入れ、`(size_t)-1` を返す。変換できた所まで
  入出力のポインタと残りの大きさを進める。
- `iconv(cd, NULL, NULL, &op, &ol)` でシフト状態を吐き出し、`iconv(cd, NULL, NULL, NULL, NULL)`
  で初期状態へ戻す。`iconv_open` の失敗は `(iconv_t)-1`、`iconv_close` の不正な記述子は `EBADF`。
- UTF-16LE / UTF-16BE は復号の先頭に BOM があれば読み飛ばし、符号化で BOM は出さない。
- JIS の表は FreeBSD の表に合わせ、**JIS X 0208:1990 の 0x213D は U+2014 に復号、U+2015 は
  0x213D に符号化**する。Shift_JIS と EUC-JP の 0x5C / 0x7E は U+00A5 / U+203E に対応する。
- ISO-2022-JP は JIS X 0208:1978 / 1990、JIS X 0212、ASCII / ローマ字の切替、半角カナを扱う。
- CLI の `-c` は `EILSEQ` の入力バイトを 1 つ飛ばして続ける。ファイル末尾の不完全列は
  `-c` でもエラーにする（`-s` は知らせを抑えるだけ）。`-l` は他のオプション・ファイル名と
  組み合わせられない。

### 確かめたこと

- 対象: ブランチ `alpha4`、HEAD `4e4de0ac` + 作業中の変更（2026-12-18）。
- `python3 scripts/test_iconv.py` → **217 OK / 0 NG**。
  - C API を ASan + UBSan でコンパイル・実行
  - CLI の全 7x7 の文字コード組の往復、ファイル入力、複数ファイル、`-`、オプションの形、
    `-c` / `-s`、BOM、0x5C / 0x7E、JIS 0x213D / U+2015、JIS 1978 / 1990、JIS X 0212、
    4KB の読み書きの境目の多重バイト文字・シフト列
  - 全 EUC-JP / Shift_JIS / ISO-2022-JP の JIS 表往復
  - sgcc 内蔵 `<iconv.h>`: x86 / 6502 / z80 / 68000 の宣言コンパイル、M33 の `.sgx` を
    QEMU mps2-an505 で実行して `ICONV_OK`
- `scripts/test_iconv.py` の前に `scripts/gen_sgcc_iconv.py --check` で生成物が最新である
  ことを確認。`scripts/gen_sgcc_iconv.py` の `#else` の前に余分な `#endif` があり、
  非 M33 で宣言が出なかった不具合を直した。
- `scripts/test_sgcc_headers.py` のキャッシュは `apps/sgcc/sgcc_iconv.inc` の更新も
  見るようにした。
- `ninja -C build iconv`: 像 59,264 B、再配置 710、`build/sgx/iconv.sgx` 62,104 B
  （SHA-256 `f68ec2f43d23a57b03e3de6fec3423a63914bc125f3d98473b411ef9db5703c7`）。
- スタイル: `check_style.py` で `sdk/sgx/sgx_iconv.c`・`sdk/sgx/include/iconv.h`・
  `apps/iconv/iconv.c`・`scripts/host_iconv/test_iconv.c` は 0 件。
- ライセンス: `scripts/make_license_sw.py` に FreeBSD libc iconv を追加し、
  `src/filer/flicense_sw.inc` を再生成（全 31 部品）。公開ツリー `~/Project/sgnano-github`
  とサブプロジェクト 2 か所の `sdk/sgx` への反映は、まだ α4 の更新をためている段階なので
  いったん戻した（リリースエンジニアリングに入ってから行う、2026-12-18 ユーザー指示）。
- 実機 RP2350B（2026-12-18、`alpha4` HEAD `4e4de0ac` + 作業中の変更、ビルドの生像 SHA-256
  `8438a61f56037804ece919b3347494eec35da55696075d16aed929507700caa0` を
  `scripts/flash_chunks.sh` で 39 チャンク書き込み、`scripts/check_cores.sh` = `ok`）:
  - `A:/bin/iconv.sgx`（62,104 B。2026-12-18 に `S:/bin/iconv.sgx` から移して S: 側は削除）を実機のシェルから実行。`iconv -l` は
    `UTF-8 ASCII Shift_JIS ISO-2022-JP EUC-JP UTF-16LE UTF-16BE` を表示。
  - `A:/iconv_tmp` の UTF-8 入力（43 B）を `iconv -f UTF-8 -t Shift_JIS` で 32 B へ変換し、
    取り出したホストの `shift_jis` 期待値と一致。`iconv -f Shift_JIS -t UTF-8` の戻りは
    元の UTF-8 43 B と一致。`iconv -f UTF-8 -t UTF-16LE` は BOM なしの 42 B で期待値と一致。
  - 一時ファイル `A:/iconv_tmp` は削除済み。移設後は `SYSFSCK` `files=84 dirs=5 bad=0`。

### 確かめていないこと・残り

- 公開ツリー `~/Project/sgnano-github` とサブプロジェクト 2 か所への反映はリリースエンジニアリングで行う
  （いまは本体 `alpha4` にためている段階）。
- 全言語対応（UTF-32・EUC-CN・Big5 など日本語圏以外の文字コードの追加）は別エージェントに引き継ぐ（2026-12-18 ユーザー指示）。ロケール依存の変換もしない。
- 実機の `S:/man` は削除済み（2026-12-18 ユーザー指示。マニュアルページは S: に置かず外部ドライブに置く）。
  `resources/man/{en,ja}/iconv.1` はリポジトリに入れた。次に `man.7z` を作るときは外部ドライブ向けにする。
