# SGNANO ローレゾ拡張（BG 4 面・Mode 7・OBJ 変形・256x224）開発ガイド

対象: sgnano α3 ファームウェア（SGX ABI 5.21〜5.23 / 5.31〜5.32、mruby / MicroPython / SG BASIC） / 作成日: 2026-12-05

本書は、α3 で大幅に強化されたローレゾ画面機能 — **BG 最大 4 面と 5 段階オブジェクト優先度、31 kHz 256×224 表示、SNES Mode 7 風アフィン面（画面モード 8・9）、オブジェクトの回転・拡大縮小** — を 1 冊にまとめたゲーム・デモ開発者向けガイドです。

---

## 1. 画面モードと `set_mode` フラグの選び方

### 1.1 ローレゾ系画面モード一覧

| モード | 定数名（SGX） | 構成 | 特徴・用途 |
|---|---|---|---|
| `5` | `SGX_MODE_TEXT_LR` | テキスト + ローレゾ | 従来型（HUD 等をテキスト面に重ねる） |
| `6` | `SGX_MODE_LR` | ローレゾのみ | 31 kHz / 15 kHz / 24 kHz、256×224（`SGX_MODE_LR_256`）対応 |
| `8` | `SGX_MODE_TEXT_LR_M7` | テキスト + ローレゾ + **M7** | α3 起動バナーでも使用。テキスト表示＋Mode 7 アフィン面（ABI 5.23） |
| `9` | `SGX_MODE_LR_M7` | ローレゾ + **M7** | テキストなし Mode 7。15 kHz 320×240 ネイティブ表示も可能（ABI 5.23） |

### 1.2 `set_mode` 省メモリ・拡張フラグ（OR 指定）

ローレゾ面はすべて SRAM（`VMEM_PLANE`）に配置されるため、必要な面数とパターン容量をフラグで明示すると SRAM 枯渇や音楽モジュール退避を防げます。

| フラグ | 値 | 版 | 効果 |
|---|---|---|---|
| `SGX_MODE_LR_SMALL` | `0x800` | 5.4 | パターン 16 KB から許可（VGM オーバーレイ区画を借りずに開く） |
| `SGX_MODE_LR_ONE_BG` | `0x4000` | 5.15 | BG 1 面のみ（BG0 のみ、マップ 8 KB 節約） |
| `SGX_MODE_LR_FIXED` | `0x8000` | 5.20 | パターン 16 KB（256 タイル）・パレット 8 本の固定サイズで開く |
| `SGX_MODE_LR_BG3` | `0x40000` | 5.21 | BG 3 面（BG0〜BG2、マップ 24 KB） |
| `SGX_MODE_LR_BG4` | `0x80000` | 5.21 | BG 4 面（BG0〜BG3、マップ 32 KB。`ONE_BG` 併用時は 1 面） |
| `SGX_MODE_LR_256` | `0x100000` | 5.22 | モード 6 を 256×224 表示（31 kHz は 640×480 のまま中央 512×448、15 kHz は 256×224 ネイティブ、24 kHz はエラー） |

- **3 言語での指定**: `set_mode` の前に面数と省メモリを設定します。
  - Ruby: `Machine.lowres_planes = 4`, `Machine.lowres_small = true`
  - Python: `M.lowres_planes = 4`, `M.lowres_small = True`
  - BASIC: `Machine.LowresPlanes 4`, `Machine.LowresSmall 1`
- **見える画素サイズの取得（ABI 5.22）**: `sgx_video_info_t` 末尾の `lr_w` / `lr_h`（320×240 / 256×224 / 320×200）で確認できます（5.21 以前のバイナリに対しては後方互換で 44 B のみ書き込み）。

### 1.3 SRAM 消費量の目安

| 資源 | 単位サイズ | 構成別の合計 |
|---|---|---|
| パターン RAM | 8 KB 単位（16 KB〜128 KB） | `LR_FIXED` なら 16 KB 固定 |
| BG マップ RAM | 64×64×2 B = **8 KB / 面** | BG1: 8 KB / BG2: 16 KB / BG3: 24 KB / BG4: 32 KB |
| パレット RAM | 128 色 × 2 B = **256 B / 本** | 1〜64 本（最大 16 KB、`LR_FIXED` は 8 本 = 2 KB） |
| M7 ラインテーブル | 240 行 × 16 B × 2 枚（表裏） | **7,680 B**（モード 8・9 の間のみ確保） |
| OBJ 変形テーブル | 128 個 × 56 B + 240 段回転表等 | 約 **13,956 B**（回転・拡縮を使う場合のみ動的確保） |

---

## 2. BG 4 面と 5 段階オブジェクト優先度（ABI 5.21）

### 2.1 BG2・BG3 の制御 API

BG0・BG1 に加え、BG2・BG3 の表示オン／オフとスクロール位置は `lr_bg_set` / `lr_bg_get` で影レジスタへ書き込み、`lr_commit()` でフレームへ反映します。

```c
#define SGX_LR_OBJ_PRI_EXT 0x8000u
#define SGX_LR_MAX_PLANES  4
bool (*lr_bg_set)(int plane, bool enable, uint16_t sx, uint16_t sy);
bool (*lr_bg_get)(int plane, bool *enable, uint16_t *sx, uint16_t *sy);
```

### 2.2 オブジェクト優先度 5 段階（0〜4）と重ね順

オブジェクト属性 `attr` の bit15（`SGX_LR_OBJ_PRI_EXT`）が 0 のときは従来どおり優先度 `0..2`（3 は非描画）、1 のときは `3 + ((attr >> 10) & 3)`（0→3, 1→4, 2/3 は非描画）になります。面数 `T = max(面数, 2)` に対する手前からの重ね順は次のとおりです。

```
Front: OBJ pri>=T > BG0 > OBJ pri T-1 > BG1 > ... > BG(T-1) > OBJ pri 0 :Back
```

- 4 面構成（`T = 4`）では、手前から **OBJ 4 > BG0 > OBJ 3 > BG1 > OBJ 2 > BG2 > OBJ 1 > BG3 > OBJ 0** となり、4 枚の背景すべての間にオブジェクトを挟み込めます。

---

## 3. SNES Mode 7 風アフィン面（画面モード 8・9、ABI 5.23 / 5.31）

画面モード 8・9 では、BG0〜BG3 のうち任意の 1 面（既定は BG0）を走査線ごとのアフィン変換面（Mode 7）として描画します。残りの BG 面は通常のスクロール BG として同時に使えます（例: BG0 を 3D 遠近法の床、BG1 を遠景スクロール背景、OBJ をキャラクターにする）。

### 3.1 SGX ABI（C 言語）

```c
#define SGX_LR_M7_WRAP        0   /* tile map wraps around */
#define SGX_LR_M7_TRANSPARENT 1   /* outside 512x512 is transparent */

void (*lr_m7_set_affine)(int32_t a, int32_t b, int32_t c, int32_t d,
                         int32_t tx, int32_t ty);
void (*lr_m7_set_matrix)(int32_t a, int32_t b, int32_t c, int32_t d,
                         int32_t cx, int32_t cy, int32_t shx, int32_t svy);
void (*lr_m7_set_line)(int L, int32_t u0, int32_t v0, int32_t du, int32_t dv);
void (*lr_m7_clear_lines)(void);
void (*lr_m7_begin)(void);
void (*lr_m7_commit)(void);
void (*lr_m7_set_over)(int mode);
int  (*lr_m7_get_over)(void);
/* ABI 5.31: choose which BG plane (0..3) uses Mode 7 */
void (*lr_m7_set_plane)(int plane);
int  (*lr_m7_get_plane)(void);
```

- **固定小数点表現**: 係数 `a, b, c, d`・平行移動 `tx, ty`・走査線パラメータ `u0, v0, du, dv` はすべて **24.8 固定小数点（1.0 = 256）** です。中心 `cx, cy` とスクロール `shx, svy` は画素単位、走査線番号 `L` は `0..239` です。
- **表裏ダブルバッファ**: パラメータはすべて裏面テーブルへ書き込まれ、**`lr_m7_commit()` で次のフレーム先頭に一括反映**されます（前フレームの内容を保持したまま一部行だけ書き換える場合は `lr_m7_begin()` を先に呼びます）。
- **画面外領域（`over`）**: `SGX_LR_M7_WRAP` (0) は 512×512 マップを無限ループ、`SGX_LR_M7_TRANSPARENT` (1) は範囲外を透過します。
- **面の選択（ABI 5.31）**: `lr_m7_set_plane(plane)`（`0..3`、範囲外は 0）で M7 にする面を切り替えられます。M7 に選ばれた面の通常スクロール `sx/sy` は無視されます（ラスタの `clut` 加算は有効）。

**3D 遠近法フロア（走査線ごとの `lr_m7_set_line`）の計算式**
地平線 `horizon_y` より下の各走査線 `L`（距離 `z = cam_h / (L - horizon_y)`）について、カメラ向き `ang`（`cos_a`, `sin_a`）から左端テクスチャ座標 `(u0, v0)` と 1 画素あたりの増分 `(du, dv)` を 24.8 固定小数点で計算して `lr_m7_set_line(L, u0, v0, du, dv)` を呼びます。

```c
/* Example: perspective floor per scanline (24.8 fixed point, 1.0 = 256) */
api->lr_m7_clear_lines();
for (int L = horizon + 1; L < 240; L++) {
    float z  = cam_h / (float)(L - horizon);
    float du =  cos_a * z / focal;
    float dv =  sin_a * z / focal;
    float u0 = cam_x + (-sin_a * z) - du * 160.0f;
    float v0 = cam_y + ( cos_a * z) - dv * 160.0f;
    api->lr_m7_set_line(L, (int32_t)(u0 * 256.0f), (int32_t)(v0 * 256.0f),
                           (int32_t)(du * 256.0f), (int32_t)(dv * 256.0f));
}
api->lr_m7_commit();
```

---

## 4. オブジェクトの回転・拡大縮小（ABI 5.32）

128 個すべてのローレゾオブジェクトに対して、オブジェクト中央を基準とした任意の回転と縦横等倍の拡大縮小を設定できます。

### 4.1 SGX ABI（C 言語）

```c
void (*lr_obj_set_transform)(int i, unsigned rot8, int scale16);
void (*lr_obj_get_transform)(int i, unsigned *rot8, int *scale16);
```

- **`rot8`（角度）**: `0..239` の 240 段階（**1 段 = 1.5 度**、画面上で時計回り、`240..255` は 0 と同じ）。例: `60` = 90 度、`120` = 180 度、`180` = 270 度。
- **`scale16`（倍率）**: 符号付き 16 bit 指数スケール。**`scale = 2^(9 * scale16 / 32768)`**。
  - `0` = **1.0 倍**（等倍）
  - `+3641` ≈ 2.0 倍、`+7282` ≈ 4.0 倍、`+32767` ≈ 512 倍
  - `-3641` ≈ 0.5 倍、`-7282` ≈ 0.25 倍、`-32768` = 1/512 倍
- **反映と反転**: 影 OAM の `attr2` に格納され、`lr_commit()` でフレームへ反映されます。HFLIP / VFLIP は回転・拡大縮小の前に適用されます。
- **高速化のポイント**: 逆写像は 16.16 固定小数点で描画され、240 段の回転表と変換結果キャッシュ（位置依存値のみ描画時に計算）により 16 個以上の変形オブジェクトも 60 fps で描画可能です。透過タイルはオブジェクト外接矩形が小さくなるよう余白を切り詰めて配置するとさらに高速です。

---

## 5. 3 言語での対応 API と見本一覧

| 機能 | mruby (`lowres.`) | MicroPython (`M.lowres.`) | SG BASIC (`Machine.`) |
|---|---|---|---|
| 面数取得 | `planes` | `planes` | `LrPlanes` |
| OBJ 設定（回転・拡縮込み） | `obj(i,x,y,tile,w,h[,pal,pri,h,v,rot,scale])` | 同左 | `LrObj i,x,y,tile,w,h[,pal,pri,h,v,rot,scale]` |
| OBJ 取得（6 要素） | `obj_get(i)` → `[x,y,tile,shown,rot,scale]` | 同左 | `LrObjGet(i, "x"/"y"/"tile"/"shown"/"rot"/"scale")` |
| M7 有効判定 | `m7_active?` | `m7_active` | `LrM7Active` |
| M7 全体アフィン / 行列 | `m7_affine(...)` / `m7_set(...)` | 同左 | `LrM7Affine ...` / `LrM7Set ...` |
| M7 走査線設定・消去 | `m7_line(l,u0,v0,du,dv)` / `m7_clear` | 同左 | `LrM7Line ...` / `LrM7Clear` |
| M7 開始・反映 | `m7_begin` / `m7_commit` | 同左 | `LrM7Begin` / `LrM7Commit` |
| M7 画面外・対象面 | `m7_over=` / `m7_plane=` | `m7_over` / `m7_plane` | `LrM7Over [m]` / `LrM7Plane [p]` |

**代表的な見本プログラム（`samples/` および `apps/testapp/`）**

| 機能 | 3 言語見本 | SGX (C) 見本 |
|---|---|---|
| BG 4 面・OBJ 優先度 5 段 | `samples/ruby/lowres4.rb` | `apps/lr4demo/` |
| Mode 7（画面モード 8・9） | `samples/{ruby,python,basic}/mode8.*`, `mode9.*` | `apps/testapp/mode8.c`, `mode9.c`, `m7plane.c` |
| モード 6 31 kHz 256×224 | — | `apps/testapp/mode6_256.c` |
| OBJ 回転・拡大縮小 | `samples/{ruby,python,basic}/xfdemo.*` | `apps/testapp/xfdemo31.c`, `objxform.c`, `xfbench.c` |
