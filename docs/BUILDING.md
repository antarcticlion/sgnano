# ファームウェアの組み方

sgnano のファームウェア（`sgnano.uf2`）をソースから組む手順です。
この手順は、公開リポジトリの中身だけを使い、まっさらな pico-sdk と TinyUSB で組めることを確かめてあります（α3、2026-12-06）。

## 1. 要るもの

確かめた環境は Ubuntu 22.04（WSL2 を含む）です。

| 道具 | 確かめた版 | 用途 |
|---|---|---|
| `arm-none-eabi-gcc` | 10.3.1（Ubuntu の `gcc-arm-none-eabi`） | ファームウェアと SGX |
| `cmake` / `ninja` | 3.22 / 1.10 | 組み立て |
| `gcc` / `make` | 11.4 | ホストの道具（picotool・MicroPython の `mpy-cross`） |
| `python3` | 3.10 | 生成のスクリプトと検査 |
| `bison` / `flex` | 3.8 / 2.6 | SG BASIC の構文と字句 |
| `ruby` / `rake` | 3.0 / 13.0 | mruby の組み立て |
| `git` | | ソースの取得 |
| `libusb-1.0-0-dev`・`pkg-config` | | picotool（UF2 を作る） |

```sh
sudo apt install gcc-arm-none-eabi cmake ninja-build build-essential python3 bison flex ruby rake git libusb-1.0-0-dev pkg-config
```

GCC 14 でも組めますが、SRAM の使い方が変わる（約 12KB 増える）ので、配布しているファームウェアは GCC 10.3.1 で組んでいます。

## 2. ソースを取ってくる

このリポジトリと、pico-sdk 2.2.0・TinyUSB の決まったコミットを並べて置きます。

```sh
git clone https://github.com/antarcticlion/sgnano.git
git clone --branch 2.2.0 https://github.com/raspberrypi/pico-sdk.git
(cd pico-sdk && git submodule update --init lib/lwip lib/mbedtls)
git clone https://github.com/hathach/tinyusb.git
(cd tinyusb && git checkout befe85e)
```

- **TinyUSB は pico-sdk に付いてくるもの（0.18.0）ではなく、マスターの `befe85e`（2026-11-29）を使います。**
  sgnano の手直しは差分 `patches/tinyusb-master-sgnano-2026-11-30.patch` にあり、次の手順で当てます。
- pico-sdk のサブモジュールは lwIP と mbedTLS だけが要ります。

## 3. TinyUSB に差分を当てる

```sh
cd sgnano
TINYUSB_PATH=../tinyusb scripts/tinyusb_patch.sh
```

`already applied` か、当てたという表示が出れば済みです。別のコミットの TinyUSB には当たらないことがあります。

## 4. 組む

```sh
export PICO_SDK_PATH=$PWD/../pico-sdk
export PICO_TINYUSB_PATH=$PWD/../tinyusb
scripts/build.sh
```

- `PICO_TINYUSB_PATH` を指定しなければ `~/tinyusb-master` を使います。どちらも無ければ構成の段階で止まります。

- 初めての組み立てでは、mruby 4.0.0 を `build_mruby/` に取ってきて組みます（`tools/mruby/build.sh`、15〜20 分）。2 回目からは飛ばします。
- MicroPython は `third_party/micropython` から、ファームウェアの組み立ての中で組みます。
- 出来上がりは `build/sgnano.uf2`（ファームウェア）と `build/sgnano.elf`、外部実行ファイルは `build/sgx/*.sgx` です。
- 組み立てのたびに SRAM の使い方を検査します（`build/reports/sram.md`）。決まりに外れると組み立てが失敗します。

### CMake の設定

設定は `cmake -B build -D<名前>=<値>` で変えます。**一度設定した値は `build/CMakeCache.txt` に残る**ので、
既定に戻すときは `build/` を消してから組み直してください（`scripts/build.sh clean`）。
配布しているファームウェアは、すべて既定の値で組んでいます。主なものは `CMakeLists.txt` の頭にあります。

## 5. Doom と wav2mp3（任意）

Doom（GPL-2.0）と wav2mp3（LGPL、LAME）は別のリポジトリです。このリポジトリの隣に置くと、同じ組み立ての中で組んで `build/sgx/` に写します。
無ければ知らせて飛ばします（ファームウェアは組めます）。

```sh
git clone https://github.com/antarcticlion/sgnano_doomgeneric ../sgnano_doomgeneric
git clone https://github.com/antarcticlion/sgnano_wav2mp3 ../sgnano_wav2mp3
```

## 6. 書き込む

- **BOOTSEL**: ボードの BOOT ボタンを押しながら USB でつなぎ、出てきたドライブへ `build/sgnano.uf2` を写します。
- 組んだ `sgnano.uf2` はファームウェアだけです。システムのドライブ S: とフォント ROM（フラッシュの後半 8MB）は書き換えません。
  初めて書き込むボードには、リリースの `-full.uf2`（ファームウェア + S: + フォント ROM）か `-system-font.uf2` を先に書いてください。
- デバッグプローブ（SWD）で書くときは `scripts/flash_swd.sh`（OpenOCD）を使えます。

## 7. 詳細設計

ソースのコメントから Doxygen で作れます。

```sh
doxygen Doxyfile.public        # -> build/design/html/index.html
```
