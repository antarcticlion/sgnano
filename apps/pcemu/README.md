# IBM PC/AT（386SX）エミュレータ（pcemu）

- 対象: **IBM PC/AT 互換（386SX 仮定）**。自前の最小 HLE BIOS、VGA、8259A PIC、
  8253 PIT、8042 キーボード、CMOS/RTC、uPD765 FDC、IDE 風の固定ディスク。
- 状態: **プレビュー版（とりあえず動くだけのもの・α3 パッチ 1 同梱）**（2026-12-13）。
  MS-DOS 4.0（MIT）と FreeDOS 1.4 の起動、FDD/HDD イメージの読み書き、`.epc` 設定ファイル、
  ネットワークドライブ、引数なし起動のファイル選択に対応。
  **Windows 3.1 はまだまともに動かない**（開発中で、プログラムマネージャまで出ることはあるが使える状態ではない。使えるのは DOS まで）。
  OS・ROM・ディスクイメージは同梱していないため、利用者が用意する必要がある。
- 詳細な経緯・実測値: `docs/notes/devenv.md` の 2026-12-06 の節。

---

## 1. 使い方

### ビルド

```sh
ninja -C build pcemu
```

`build/sgx/pcemu.sgx` ができる。

### 実機へ置く

```sh
python3 scripts/zm.py put --remote-dir 'A:/pcemu' build/sgx/pcemu.sgx
```

### 起動

```text
RBRUN A:/pcemu/pcemu.sgx A:/pcemu/dos62.epc
RBRUN A:/pcemu/pcemu.sgx A:/pcemu/hdd.img
RBRUN A:/pcemu/pcemu.sgx -a A:/pcemu/fd.img -c A:/pcemu/hdd.img
RBRUN A:/pcemu/pcemu.sgx -a fd.img -c hd.img -ram 8192
```

- 引数なしで起動すると、ファームウェア共通のファイル選択画面を出す
  （SGX ABI 5.37 の `file_select`。`.epc` / `.img` / `.hdd` / `.vhd` / `.ima` / `.dsk` / `.bin`）。
- 拡張子 `.epc` は設定ファイルとして読む。それ以外は、2.88MB 以下を FD0、
  それより大きいものを HD0 として接続する。
- 終了: `F12`（MS-DOS 内で ESC を使うため、F12 で終了する）。

---

## 2. 設定ファイル（`.epc`）

`#` または `;` から行末までコメント。`key = value`。値が `A:/...` のような
絶対パスでなければ、設定ファイルのあるフォルダからの相対パスとして読む。

```ini
# フロッピー（0 = A:, 1 = B:）
fd0 = dos621_1.img
fd1 = dos621_2.img

# ハードディスク（0 = C:, 1 = D:）
hd0 = hdd.img

# メモリ（1024..16384 KB、既定 4096）
ram_kb = 8192

# 起動ドライブ（auto / fd0 / hd0）
boot = auto

# sgnano のネイティブドライブを DOS のドライブとして見せる（D:..Z:）
net_drive = Z
net_root = A:/
```

- `net_root` 以下が、エミュレータの DOS から `Z:` として見える。
- ネットワークドライブは DOS の INT 2Fh AX=11xxh リダイレクタで実装している。
  DOS 5.0 以降／FreeDOS(98) の CDS（88 バイト）を前提にする。FreeDOS 1.4 の
  カーネルは CDS が 112 バイトでレイアウトが違うため、そのままでは `Z:` を
  認識しない（今後の課題）。

---

## 3. ディスクイメージ

| 種類 | 形式 | 備考 |
|---|---|---|
| FDD | Raw（`.img` / `.ima` / `.dsk`） | 160KB〜2.88MB。512B セクタ。読み書き対応（書き戻し） |
| HDD | Raw（`.img` / `.hdd`） | MBR + FAT16 等。読み書き対応。CHS は 16 heads / 63 sectors/track |

- HDD のシリンダ数は `総セクタ数 / (16 * 63)` で決める（最大 1024）。
- HDD イメージはホストで MBR と FAT を作っておくとよい。例:

```sh
# 32MB の空イメージ + MBR（区画は LBA 63 から）
python3 - <<'PY'
import struct
size_mb = 32
total = size_mb * 1024 * 1024 // 512
start = 63
sectors = total - start
img = bytearray(size_mb * 1024 * 1024)
def chs(lba, heads=16, spt=63):
    c = lba // (heads * spt); h = (lba // spt) % heads; s = lba % spt + 1
    return bytes([h, ((c >> 2) & 0xC0) | s, c & 0xFF])
e = bytearray(16); e[0] = 0x80; e[1:4] = chs(start); e[4] = 0x06
e[5:8] = chs(total - 1); e[8:12] = struct.pack('<I', start)
e[12:16] = struct.pack('<I', sectors)
img[0x1BE:0x1CE] = e; img[0x1FE:0x200] = b'\x55\xaa'
open('hdd.img', 'wb').write(img)
PY
mkfs.fat --offset=63 -F 16 -g 16/63 -h 63 -D 0x80 hdd.img 32768
```

- ホスト側でファイルを入れたいときは `scripts/host_fat` を使う:

```sh
SGNANO_HOST_BS=512 ./host_fat hdd.img P 63 m DOSSRC
SGNANO_HOST_BS=512 ./host_fat hdd.img P 63 W DOSSRC/COMMAND.COM /path/to/COMMAND.COM
```

---

## 4. 対応状況

| 項目 | 状態 |
|---|---|
| 386SX CPU（リアル/プロテクト、A20） | ○ |
| VGA テキスト（00h〜03h, 07h） | ○ |
| VGA グラフィック（0Dh/0Eh/10h/12h/13h, CGA 04h/06h） | ○ |
| 8259A PIC / 8253 PIT / 8042 キーボード / CMOS RTC | △（最小限） |
| uPD765 FDC（DMA Ch2） | ○（BIOS INT 13h と直接ポート） |
| 固定ディスク（INT 13h、CHS/EDD） | ○（読み書き） |
| INT 15h AH=87/88（HIMEM） | ○ |
| INT 13h 拡張（AH=41/42/43/48） | ○ |
| ネットワークドライブ（INT 2Fh AX=11xxh） | ○（DOS 5+ / FreeDOS(98) の CDS） |
| CD-ROM / ATAPI | × |
| マウス / サウンド / シリアル / プリンタ | × |
| EMS（EMM386） | ×（HIMEM の XMS のみ） |

---

## 5. 試験

- ホスト: `python3 scripts/test_pcemu.py`（9 項目）。
- ホスト診断ランナー: `scripts/host_cpu/run_pcemu.c`（FDD 1 枚）、
  `scripts/host_cpu/run_pcemu2.c`（FDD/HDD、ファイルへ書き戻し）は開発用。
- 実機: `A:/pcemu/pcemu.sgx` とイメージを置いて `RBRUN`。

---

## 出所・ライセンス（2026-12-13）

- **sgnano 用の実装**。PCem/86Box・DOSBox・Bochs・QEMU・NP2/NP2kai・MAME に特有の識別子は、`apps/pcemu/` と
  CPU の部品 `apps/lib/cpu/` に見つかっていない（名前で探した範囲。2026-12-13）。
  - CPU は sgnano の共通の部品 `apps/lib/cpu/`（`cpu8086`・`cpu386`。pc98emu・sidplay と共有）。
  - BIOS は自前の HLE（`bios.c`）。ROM の中身は起動のときに組み立てる（IRET の並び、VGA の頭 `55 AA` と `INT 10h`）。
    IBM や他社の BIOS ROM・VGA の文字の形は入れていない。
- **OS とディスクの像は配らない**（使う人が用意する）。MS-DOS 4.0 は Microsoft が MIT で公開したもの、FreeDOS は GPL。
  どちらもこのリポジトリと配る物には入れていない。
- Windows 用の表示ドライバの試作 `tools/win16drv/` は、Microsoft Windows 3.0 DDK（プレリリース版）のデータを写しているので
  公開しない（`scripts/make_public_source.sh` の `DROP`）。

