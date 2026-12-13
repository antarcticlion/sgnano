# pc98emu の sgnano ネイティブ 256色ディスプレイドライバ（設計メモ）

2026-12-08。Windows 3.0B/3.1 を PC-98 エミュレータ（`pc98emu`）で 256 色にするための、
**sgnano ネイティブ**の表示経路の設計メモ。PEGC の互換経路（`1aee773d`）とは別に、
ゲストが 8bpp をリニアに書くだけの軽い経路を用意する（`46642882`）。PC エミュ側の実装は
済み。Windows 側は **OpenWatcom 2.0 で NE の DLL を作れることを確認**し（2026-12-08）、
試作が `tools/win16drv/` にある。Windows 3.0B での読み込み・表示はまだ未確認。

## 1. ハードウェアの口（pc98emu が用意するもの）

| もの | 中身 |
|---|---|
| `0xE004` | `1` = ネイティブ 256色モード ON、`0` = OFF。ON の間は表示がモード 3（CLUT8）になる |
| `0xC00000`〜`0xC4AFFF` | **リニア FB（300KB、640×480×1B）**。描画ページ（`0xA6` のバンク）に直結 |
| `0xA8` / `0xAA` / `0xAC` / `0xAE` | パレット番号（0..255）/ 緑 / 赤 / 青（各 8 ビット） |
| `0xA4` | 表示ページ（FB のページ 0/1） |
| `0xA6` | 描画ページ（`0xC00000` の窓が指すページ） |
| `0x9A8` | 0 = 400 ライン（24kHz）、1 = 480 ライン（31kHz）。いまは記録のみ |

- パレットは PEGC と同じポートなので、PEGC 用のドライバのパレット処理をそのまま使える。
- 表示は 640×480 の FB の**上 400 行**が 640×400 の画面（下 80 行は黒）。

## 2. Windows 側のドライバ（案）

**【訂正 2026-12-08】Windows 3.0B には PEGC ドライバが無い**（ユーザー確認）。3.0B の
製品情報には PC-9821 用 256色ドライバの記載があるが、手元の 3.0B には入っていない
（3.0/3.0A の可能性）。したがって **PEGC ドライバを土台にはできない**。

選べる道:

- **A. Windows 3.0 用の 8bpp ディスプレイドライバを一から書く**（本命）。
  - 16 ビット Windows の「ダム・フレームバッファ」ドライバ。`Enable` / `Disable` /
    `SetPalette` / `BitBlt` / `Output` / `ColorInfo` など最小の口。
  - ハードウェアの口は §1 のとおり（`0xE004`、`0xC00000`、パレット、`0xA4`/`0xA6`）。
  - **OpenWatcom 2.0 で NE の DLL を作れることを確認済み**（2026-12-08）。`wcc` と
    `wlink` の `form windows dll` を使う。試作は `tools/win16drv/`。
  - `windows.h` は GDI の `ExtTextOut` などを別の型で宣言しているため、ドライバでは
    インクルードせず、必要な型と KERNEL の関数（`AllocSelector` / `SetSelectorBase` /
    `SetSelectorLimit` / `FreeSelector`）だけを自前で宣言する。
- **B. Windows 3.1 の PEGC ドライバを 3.0 に移植する**（3.1 が手元にあるなら）。
  - 3.0 と 3.1 でドライバの口が少し違い、リスクがある。
- **C. 第三者の 3.0 用 256色ドライバを探す**（PC-9821 用など）。
- **D. まずは 3.0B 標準の 16色（EGC）ドライバで動かす**（256色は後回し）。

**推奨: A**（ネイティブの口は単純なので、最小のダム・フレームバッファドライバで足りる）。
B/C は種が見つかれば近道。D は 256色にならないが、Windows 自体の動作確認には使える。

## 3. いま足りないもの

- **Windows 3.0B のフロッピー**（まだ吸出していない）。Windows 3.0B で読み込ませて、
  表示・描画・文字・カーソルを確かめるのに要る。
- **OEMBIN のリソース**。`fonts.bin`（`OEMBIN` の fonts）、`config.bin`（1）、
  `colortab.bin`（2）は `tools/win16drv/make_res.py` で作って DLL に入れている
  （DDK の `display/8plane/v7/res/96x96` のデータを写した）。**カーソル・アイコン・
  ビットマップのリソースはまだ入れていない**。Windows 3.0B でアイコンや画面の部品が
  欠けるときは、DDK の `rc-high.rc` を参考に `wrc` で足す。
- **16 ビット Windows の NE を作る道具**: OpenWatcom 2.0 のスナップショットで作れる
  ことを確認済み（`build_tools/openwatcom` に展開）。`ia16-elf-gcc` は MZ までで、
  NE の DLL は作れない。
- 代替: ドライバを**バイナリでパッチ**する道もある（PEGC や 8514 のドライバの
  FB 番地・モード設定の定数を書き換える）。ただし 3.0B に PEGC ドライバが無いので、
  いまは自前のドライバ（A）が本線。

## 4. 試し方

1. `tools/win16drv/build.sh` で `build/win16drv/sgn256.dll` を作る。
2. Windows 3.0B のフロッピーを吸出し、`sgn256.dll` を Windows の `SYSTEM`
   ディレクトリへ `SGN256.DRV` の名前でコピーする。
3. `SYSTEM.INI` の `[boot]` の `display=` を `sgn256.drv` に差し替える
   （Windows 3.0 の表示ドライバは `SYSTEM.INI` の `display=` で指定する）。
4. pc98emu で Windows 3.0B を起動し、256 色で描けるか確認する。うまくいかない
   ときは `0xE004` が 1 になっているか、`0xC00000` の FB に書き込まれているかを
   pc98emu 側で見る。

## 5. OpenWatcom でのビルド（確認済み）

2026-12-08 に OpenWatcom 2.0 のスナップショット
（`open-watcom-v2` の `Last-CI-build` の `ow-snapshot.tar.xz`）で確認した。

```sh
mkdir -p build_tools/openwatcom
curl -L -o /tmp/ow-snapshot.tar.xz \
  https://github.com/open-watcom/open-watcom-v2/releases/download/Last-CI-build/ow-snapshot.tar.xz
tar -xJf /tmp/ow-snapshot.tar.xz -C build_tools/openwatcom
./tools/win16drv/build.sh
```

- コンパイル: `wcc -bt=windows -bd -ml -zW -i<OWROOT>/h/win -i<OWROOT>/h`
- リンク: `wlink` の `form windows dll` + `libentry.obj` + `windows.lib` + `clibl.lib`
- リソース: `make_res.py` で `fonts.bin` / `config.bin` / `colortab.bin` と
  `sgn256.rc` を作り、`wrc -30 -r` で `sgn256.res` にする。
- 出力: `build/win16drv/sgn256.dll`（5,644 B、`file` で
  `MS-DOS executable, NE for MS Windows 3.x (DLL or font)`）

つまずいた点:

- ドキュメントの `system windows_dll` は、このスナップショットの `wlink` では
  `undefined system name` になった。`form windows dll` なら通る。
- `CreateBitmap` は V7 ドライバと同じ **cdecl**（`__cdecl`）なので、シンボルは
  `_CreateBitmap`。`export CREATEBITMAP.20=_CreateBitmap` と書く。
- `windows.h` は GDI の `ExtTextOut` などを別の型で宣言しているので、ドライバでは
  インクルードしない（§2 の A を参照）。

## 6. 参照

- `apps/pc98emu/pc98.c`（`0xC00000` の窓、`pegc_fb`）
- `apps/pc98emu/egc.c`（`0xE004`、パレット）
- `apps/pc98emu/pc98emu.c`（モード 3 の切替）
- `tools/win16drv/sgn256.c`（Windows 3.0 用ドライバの試作）
- `tools/win16drv/README.md`（ビルドと未確認のこと）
- `docs/sgx_abi.md` §5.51（`fb_acquire_ex`）
- コミット `46642882`（ネイティブ経路）、`1aee773d`（PEGC）
- Microsoft Windows 3.0 DDK Pre-release（`neozeed/Windows_3.0_ddk_prerel_19900501`）。
  `display/8plane/v7` の `vgavram.def`、`enable.asm`、`vga.asm`、`trn_pal.asm`、
  `output.asm`、`scanline.asm`、`pixel.asm`、`scanlr.asm`、`robject.asm`、
  `bitblt.asm` を参照した。DDK のコードはリポジトリに入れていない。
