> **【訂正 2026-12-01】** P ボードは解体し、以後は **F ボード**（C ボードから音の出力・音の ADC・MIDI・DDC・VGA 5V を省いたもの）として扱う。現在のピンの予定は [`board_pinmap.md`](board_pinmap.md) を見ること。この文書の P ボードの記述は当時の記録として残す。

# ボード入れ替えの準備（2026-11-10）

## いまのボードの状態

- ファーム: `sgnano` commit `27cccfa`（SGX ABI 4.8、`put_block` の行 memcpy 版）
- アプリ: `S:/bin/SGS35.SGX` **360,128 B**（xsystem35 commit `f53d970`）
- 設定:
  - `S:/SystemSettings/kiosk.cfg`: `enabled = 0`（キオスク OFF）
  - `S:/SystemSettings/Startup.cfg`: `path = S:/bin/SGS35.SGX`、`args = A:/TOUSHIN2/GAMEDATA`（`-kiosk` なし）
  - `S:/SystemSettings/FileTypes.cfg`: `ald = S:/bin/SGS35.SGX %d`
- ゲームデータ: `A:/TOUSHIN2/GAMEDATA`（USB HDD）
  - セーブ: `闘神ⅡSA.asd` / `SB.asd` / `SC.asd`（3番まで）、`Volume.sav`
- `S:` の中身（バックアップ対象）:
  - `S:/SystemSettings/*.cfg`
  - `S:/bin/*`（`SGS35.SGX`、`System39.ain`、`testSA.ALD`、`mplay.sgx` など）
  - `S:/sbin/*`、`S:/vgmchips/*`、`S:/SystemFiles/*`
  - `S:/testapp` は必要なら（容量が大きいので既定では除外）

## フラッシュ後半 8MB のバックアップ（2026-11-10）

- 保存先: `board_backup/2026-11-10/`
- `flash_second_half_8m.bin`: 生イメージ 8MB（`0x10800000` から）
  - `0x10800000`〜`0x10BFFFFF`: S:（FAT12、4MB）
  - `0x10C00000`〜`0x10FFFFFF`: EmbFont16 ROM（4MB、57,404 文字）
- `flash_second_half_8m.uf2`: BOOTSEL 用（S: とフォントをまとめて）
- `s_drive_4m.uf2`: S: だけ（4MB、`0x10800000` から）
- `font_rom_4m.uf2`: フォント ROM だけ（4MB、`0x10C00000` から）
- `sgnano_firmware.uf2`: 前半 8MB のファーム（現在のビルド `27cccfa`、S:/フォントなし）
- SHA-256 は `board_backup/2026-11-10/SHA256SUMS`。
- 旧ボードの S: の FAT とフォント ROM の `FONT` magic を確認済み。
- 詳細は `board_backup/2026-11-10/README.md`。

**移行の順番（推奨）**:

1. `sgnano_firmware.uf2`（前半のファーム）
2. `s_drive_4m.uf2`（S:）＋ `font_rom_4m.uf2`（フォント）
   - まとめてよければ `flash_second_half_8m.uf2` 1 つでもよい。

## 新しいボードで確認すること

1. **ハードウェアが同じか**
   - C ボードは RP2350B、16MB フラッシュ、8MB PSRAM、5V 外部給電。
     S: は P ボードと同じ `0x10800000` から 4MB の FAT12、`0x10C00000` からフォント ROM。
   - ピン配置は `docs/board_c_plan.md` の差分を参照（GP30/31 の KEY、GPIO A0〜A7、
     ADC 46/47、MIDI 42/43、DDC なし）。
   - PicoProbe（SWD）の有無、BOOTSEL ボタンの有無。
   - 違う場合はファームのピン配置・PSRAM 初期化・S: の作りを確認してからビルドする。
2. **ファームを書き込む**
   - SWD: `SGNANO_FLASH_NO_CD_STOP=1 ADAPTER_SPEED=100 scripts/flash_swd.sh`
   - **HDD は外す**（HDD 接続中は erase の途中で probe が切れた）
   - UF2 が使えるなら `build/sgnano.uf2` を BOOTSEL のドライブへコピーする方が確実
3. **S: を復元する**
   - 旧ボードの S: は `board_backup/2026-11-10/` に保存済み（8MB、S: 4MB + フォント ROM 4MB）。
   - **先に前半 8MB のファーム**を書く。そのあと BOOTSEL で
     `board_backup/2026-11-10/flash_second_half_8m.uf2` をコピーする。
   - SWD の場合は `flash_second_half_8m.bin` を `0x10800000` へ書く（100 kHz、HDD を外す）。
   - `SystemSettings` を確認する（`kiosk.cfg` の `enabled = 0`、`Startup.cfg` に `-kiosk` なし）。
4. **HDD を戻す**
   - `DRIVES` / `MSCINFO` で `78140160 blocks` を確認
   - 0 blocks なら `USBRESET A:`、F5、HDD の電源入れ直し
5. **起動確認**
   - `RBRUN S:/bin/SGS35.SGX<TAB>A:/TOUSHIN2/GAMEDATA`
   - `SGS35: game folder A:/TOUSHIN2/GAMEDATA`
   - `SGS35: kiosk mode` が出ないこと
   - 音声 voice 0/1 が 44100Hz、`[gfx] world 1280x400 depth=8`
   - キャンプの矢印、Ctrl+Alt のキーボードマウス、Shift、設定、3番ロード
6. **旧ボードはすぐ消さない**
   - 新ボードでセーブ・ロード・通しプレイを確認するまで、旧ボードの S: と HDD を残す

## S: バックアップの方法（案）

- ファイラーが `S:/` を開いていて、ゲームが動いていない状態で、PC から:
  - `scripts/zm.py get --remote-file "S:/SystemSettings/kiosk.cfg" <backup>/SystemSettings`
  - 必要なファイルを順に ZGET する
- 再帰バックアップ用のスクリプトを用意する場合は、`LIST` の
  `@SG LIST F ...` / `D ...` をたどって ZGET する
- S: は容量が厳しいので、`testapp` や古いテストアプリは移さない

## 保留中の項目（新ボードで続ける）

- 音が出ない件: `Volume.sav` は BGM 90 / SE 75 でミュートなし。音声ストリームは開いている。
  ゲームの BGM/SE が FM/SSG か PCM か、`mplay.sgx` で音声ハードを確認する。
- `Undefined Command:@ page,index` の page/index をログで特定する。
- `save_loadPartial: endian mismatch` は存在しないスロットを読んだときの警告で、3番ロードは成功。
- `commandG0: G0 num: num = 0!!` は `G0 0`（CG クリア）の警告で、xsystem35 は続行する。

## SWD で後半 8MB を分割して書く（2026-11-10 の実際の手順）

8MB を 1 回の OpenOCD で書くと途中で probe が外れることがあるので、256KB ずつ書いて
チャンクごとに verify する。失敗したら `START_CHUNK` でそのチャンクから再開する。

```sh
ADAPTER_SPEED=1000 FLASH_CHUNK=262144 RETRIES=5 \
  scripts/flash_second_half.sh board_backup/2026-11-10/flash_second_half_8m.bin
# 例: chunk 5 まで ok、chunk 6 で probe が外れた
ADAPTER_SPEED=1000 FLASH_CHUNK=262144 RETRIES=5 START_CHUNK=6 \
  scripts/flash_second_half.sh board_backup/2026-11-10/flash_second_half_8m.bin
```

- `0x10800000`（S: 4MB）と `0x10C00000`（フォント ROM 4MB）をまとめて書く。
- 書き終わったら `scripts/flash_chunks.sh` で前半のファームを書く。
- probe の再アタッチ後は `/dev/ttyACM0` と `lsusb` の `2e8a:000c` を確認する。

## 2026-11-10 C ボードの起動確認

- 後半 8MB（S: + フォント ROM）を `scripts/flash_second_half.sh` で書き、前半のファームを
  `scripts/flash_chunks.sh` で書いた。probe が 1 回外れたが、`START_CHUNK` で再開して完走。
- 起動後: `BOARD` → **C**、`RSTAT` → 0（アプリは走っていない）、S:/ に SystemSettings・bin・
  testapp・vgmchips がある。`S:/bin/SGS35.SGX` 360,128 B。
- キオスク: `S:/SystemSettings/kiosk.cfg` は `enabled = 0`、`Startup.cfg` の args は
  `A:/TOUSHIN2/GAMEDATA` で `-kiosk` なし。
- 次の確認: C ボードの音声（PT8211 x4、LSJ）・GPIO A0〜A7・ADC（GP40/41 = A6/A7 と GP46/47 = L/R）・
  MIDI（ABI 5.1 で実装済み。GPIO/PIO2 は `gpiotest.sgx 34` が 13/13 PASS、ADC は `adctest.sgx` が 19/19 PASS、MIDI は `midiloop.sgx` が 8/8 PASS）。
- C ボードの音声の初回確認: `S:/testapp/sound.rb` を 5 秒動かし、`[audio] ticks=2002 switches=284
  timeouts=1 abort_max=1us fifo_stall=0/0/0/0/0/0`。音切れの大きな兆候はない（聴感はこれから）。
- `BOARD` は C、`RSTAT` は 0（アプリなし）。S: の `kiosk.cfg` は `enabled = 0`、
  `Startup.cfg` の args に `-kiosk` なし。
