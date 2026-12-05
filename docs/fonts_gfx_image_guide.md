# SGNANO TrueType フォント導入・文字装飾・画像処理ガイド

対象: sgnano α3 ファームウェア（SGX ABI 5.24〜5.29 / 5.33 / 5.36、mruby / MicroPython / SG BASIC） / 作成日: 2026-12-05

本書は、α3 で強化された **TrueType / OpenType / TTC フォントの導入と利用、文字装飾・回転、PDF 向けサブセット TTF 生成、および画像 6 形式の読み書き・EXIF・変形** について、ユーザー向け手順と開発者向け API（SGX C＋3 言語）をまとめたガイドです。

---

## 1. TrueType / OpenType / TTC フォントの導入（ユーザー向け）

sgnano は内蔵フォント ROM（EmbFont16）に加え、USB ドライブに置いた外部の TrueType（`.ttf`）・OpenType（`.otf`）・TrueType Collection（`.ttc`）を直接読み込んで描画できます。IPA フォント（約 6 MB）や Noto CJK（約 20 MB）のような巨大ファイルも、小さな管理テーブルだけを PSRAM に置き、グリフ輪郭はファイルからページ単位で読み出すため省メモリで動作します。

### 1.1 ファイラーからのインストール手順

外部フォントはそのまま開くのではなく、**ファイラーからインストールして異体字索引（`.ivs`）を作る**必要があります（未インストール／フォント更新後に索引が一致しない場合は `-SGX_ENOENT` で拒否されます）。

1. IPA フォント（IPAmj明朝・IPAゴシック等）や Noto フォントを各自で入手し、USB ドライブへ置きます（フォント自体は配布物に含まれません）。
2. ファイラーで `.ttf` / `.otf` / `.ttc` ファイルを選び、コンテキストメニューから **「フォントをインストール」** を実行します。
3. `S:/SystemSettings/Fonts.cfg` の `dir=`（既定 `A:/Fonts`）へファイルがコピーされ、同じフォルダに異体字索引（`.ivs`）が自動生成されます（すでに `dir=` 内にある場合はコピーせず索引のみ生成）。

**`.ivs` 索引ファイルの命名規則**
- 単一フォント（`.ttf` / `.otf`）および TTC の face 0: `<フォント絶対パス>.ivs`
- TTC の face N（N >= 1、最大 64 face を一括生成）: `<フォント絶対パス>.<N>.ivs`
- 異体字（`cmap` format 14）が 0 件のフォントでも 40 バイトの「0 件索引」を作成し、「未インストール」と区別します。起動時はフォント本体のサイズと `mtime` の一致を検証します。

### 1.2 `S:/SystemSettings/Fonts.cfg` の書式と探索順

`S:/SystemSettings/Fonts.cfg` では、保存ディレクトリ・エイリアス（別名）・予備フォント（フォールバック）を設定します。

```
# S:/SystemSettings/Fonts.cfg example
dir=A:/Fonts
ipa_gothic=A:/Fonts/ipag.ttf
ipa_mincho=A:/Fonts/ipam.ttf
ipa_mj=A:/Fonts/ipamjm.ttf
noto_jp=A:/Fonts/NotoSansCJK-Regular.ttc#1
fallback=A:/Fonts/acgjm.ttf
```

- `dir=`: フォントの保存先・検索先ディレクトリ（最大 4 件まで指定可、省略時は `A:/Fonts`）。
- `name=path`: 別名定義。TTC の 2 面目以降は末尾に `#N`（0 始まり）を付けます。呼び出し時に `#N` を省略すると `Fonts.cfg` 側の `#N` が使われます。
- `fallback=`: 主フォントに字形が無い文字（GJ の第 16 面 PUP 等）を補う予備フォント。
- **探索順**: 絶対パス → プログラムのフォルダ → `Fonts.cfg` の別名（`name=`） → `dir=`（上から順）。

---

## 2. TrueType 描画・文字装飾・回転 API（ABI 5.24〜5.29）

TrueType フォントは、モード 2（RGB555）では 4×16 標本のアンチエイリアス付きで滑らかに描画されます（CLUT8 / CLUT4 では 50% 超の覆いで二値描画）。ROM フォントへ戻すときは `gfx_font(t, SGX_FONT_ROM, ...)` を呼びます。

### 2.1 SGX ABI（C 言語）

```c
/* ABI 5.24: external TrueType / OpenType / TTC font */
int  (*gfx_font_file)(int t, const char *path, int32_t height,
                      unsigned weight, unsigned flags, unsigned escapement);
/* ABI 5.25 - 5.29: text effects and rotation */
void (*gfx_text_alpha)(int t, unsigned body, unsigned aa);
void (*gfx_text_outline)(int t, uint32_t color, unsigned width);
void (*gfx_text_shadow)(int t, uint32_t color, int32_t dx, int32_t dy,
                        unsigned strength);
void (*gfx_text_texture)(int t, int image, int32_t scale_pct, int32_t angle_deg);
void (*gfx_text_rotate)(int t, unsigned angle8);
```

| 関数 | 版 | 引数と挙動 | 対象面・制約 |
|---|---|---|---|
| `gfx_font_file` | 5.24 | `weight` は `SGX_FW_NORMAL` (400) / `SGX_FW_BOLD` (700)、`flags` は `SGX_FF_ITALIC` (1) / `UNDERLINE` (2) / `STRIKEOUT` (4)、`escapement` は 0 / 900 / 1800 / 2700（0.1 度）。成功 `0`、失敗は負（`-SGX_ENOENT` 等） | モード 2 / 3 / 4 / 7・Image（AA は RGB555 のみ） |
| `gfx_text_alpha` | 5.25 | `body`（文字芯）と `aa`（AA の縁）の不透明度を `0..255` で指定（255 = 不透明） | **RGB555 専用**（CLUT では無効） |
| `gfx_text_outline` | 5.26 | `width` 画素（`0` = なし、上限 `16`）の丸ペン輪郭を本体の下に描画。AA・`text_alpha` 対応 | モード 2 / 3 / 4 / 7・Image |
| `gfx_text_shadow` | 5.27 | オフセット `dx`/`dy`（±64 px）、強さ `strength`（`0..255`、0 = なし）。描画順は「影 → 縁取り → 本体」 | モード 2 / 3 / 4 / 7・Image（ブレンドは RGB555） |
| `gfx_text_texture` | 5.28 | 文字本体を画像ハンドル `image` で塗る（負値で解除）。`scale_pct` は `5..800` %（100 = 1 倍）、`angle_deg` は度。繰り返し対応 | **RGB555 専用** |
| `gfx_text_rotate` | 5.29 | 輪郭を時計回りに回転。`angle8` は `0..239`（1 段 = 1.5 度、`240..255` は 0 と同じ）。最初の字のベースライン中心 | モード 2 / 3 / 4 / 7・Image すべて有効 |

### 2.2 3 言語（mruby / MicroPython / SG BASIC）での対応

Ruby と Python は `fb` / `bitmap` / `Image` の各ターゲットで同じメソッド名を持ち、いずれも自身（`self`）を返すためメソッドチェーンが可能です。BASIC は FB がそのまま、Bitmap は先頭に `Bm`、Image は先頭に `Img`＋第 1 引数ハンドル `h` を付けます。

| 機能 | mruby | MicroPython | SG BASIC（FB の例） |
|---|---|---|---|
| フォント読込 | `font_file(path, h=16, w=FW_NORMAL, fl=0, esc=0)` | `font_file(path, h=16, w=400, fl=0, esc=0)` | `Machine.FontFile path$[,h,w,fl,esc]` |
| 不透明度 | `text_alpha(body, aa=255)` | `text_alpha(body=255, aa=255)` | `Machine.TextAlpha body[,aa]` |
| 縁取り | `text_outline(c, width=1)` | `text_outline(c, w=1)` | `Machine.TextOutline color[,width]` |
| 影 | `text_shadow(c, dx, dy, str=255)` | `text_shadow(c, dx, dy, str=255)` | `Machine.TextShadow color,dx,dy[,str]` |
| テクスチャ | `text_texture(img, scale=100, ang=0)` | `text_texture(img, scale=100, ang=0)` (`None` で解除) | `Machine.TextTexture img[,scale[,ang]]` |
| 回転 | `text_rotate(angle8)` | `text_rotate(angle8)` | `Machine.TextRotate angle8` |

見本: `samples/ruby/ttfdemo.rb`, `samples/python/ttfdemo.py`, `samples/basic/ttfdemo.bas`, `apps/ttfdemo/`（テクスチャ素材 `samples/ttfdemo/tex.png`, `tex_alpha.png`）。

---

## 3. PDF 向けベクタ文字・サブセット TTF API（ABI 5.33・SGX 専用）

PDF へ埋め込むためのコンパクトなサブセット TTF を生成する API です（SGX C 専用、3 言語非公開）。Fumit の PDF 書き出しで使用しています。

```c
typedef struct {
    int32_t upem;                    /* unitsPerEm */
    int32_t ascent;                  /* hhea ascender */
    int32_t descent;                 /* hhea descender */
    int32_t xmin, ymin, xmax, ymax;  /* head bbox */
} sgx_font_metrics_t;

uint32_t (*gfx_font_gids)(int t, const char *utf8, uint32_t len,
                          uint16_t *gids, uint32_t max);
bool     (*gfx_font_metrics)(int t, sgx_font_metrics_t *o);
uint16_t (*gfx_font_advance)(int t, uint16_t gid);
uint32_t (*gfx_font_subset)(int t, const uint16_t *gids, uint32_t ngids,
                            uint8_t *dst, uint32_t cap);
```

- **`gfx_font_gids`**: UTF-8 文字列を元フォントの GID 列へ変換し文字数を返します（異体字セレクタは飛ばし基底字の GID を返します）。
- **`gfx_font_metrics` / `gfx_font_advance`**: フォント全体のメトリクスと各 GID の送り幅を font units 単位で返します。
- **`gfx_font_subset`**: `gids[0..ngids-1]` で指定した使用グリフだけを **`0..N-1` に詰め直したコンパクトなサブセット TTF**（`head`/`hhea`/`maxp`/`hmtx`/`loca`/`glyf`/`post`、合成グリフの参照部品も末尾に追記してリマップ）を生成し、書き出したバイト数を返します。**TrueType（`glyf`）専用**であり、CFF フォント・有効字 0 件・8,192 字超過・バッファ不足時は `0` を返します。

---

## 4. 画像 6 形式の読み書き・EXIF・変形（ABI 5.36）

α3（ABI 5.36）で画像処理が大幅に強化され、WebP（libwebp 1.5.0）と BMP を含む **6 形式の読み込みと 6 形式の書き出し**、**EXIF（GPS 含む）の解析と自動向き補正**、**回転・反転・切り抜き・拡大縮小** が SGX と 3 言語すべてで利用できるようになりました。

### 4.1 対応フォーマットと品質・透過仕様

| 形式 | 読み込み | 書き出し定数 | アルファ透過・品質の仕様 |
|---|---|---|---|
| PNG | 可 | `SGX_SAVE_PNG` (0) | 8 bit アルファ保持 |
| JPEG | 可 | `SGX_SAVE_JPEG` (1) | 品質 `1..100`（`0` = 既定 `90`）。アルファは破棄 |
| GIF | 可（1 枚目） | `SGX_SAVE_GIF` (2) | RGB555 はメディアンカット 256 色（α < 128 を透明色、255 色+透明）。CLUT は番号とパレットを維持 |
| TIFF | 可 | `SGX_SAVE_TIFF` (3) | 無圧縮 RGB / RGBA（8 bit アルファ保持） |
| WebP | 可（可逆/非可逆/α/アニメ 1 枚目） | `SGX_SAVE_WEBP` (4) | 品質 `1..100`（`0` = `90`）、**`101` で可逆（lossless）**。8 bit アルファ保持 |
| BMP | 可 | `SGX_SAVE_BMP` (5) | アルファありで 32 bit（V4 ヘッダ）、なしで 24 bit |

- **EXIF 自動向き補正**: JPEG / TIFF / WebP / PNG 読み込み時は既定で EXIF Orientation（1〜8）を自動適用して正立画像にします。補正を無効にしたい場合は読み込みフォーマットに `SGX_GFX_LOAD_NO_ORIENT` (`0x100u`) を OR 指定します。

### 4.2 SGX ABI 5.36（C 言語）

```c
#define SGX_GFX_LOAD_NO_ORIENT 0x100u
enum { SGX_SAVE_PNG=0, SGX_SAVE_JPEG, SGX_SAVE_GIF,
       SGX_SAVE_TIFF, SGX_SAVE_WEBP, SGX_SAVE_BMP };
enum { SGX_XF_ROT90=0, SGX_XF_ROT180, SGX_XF_ROT270,
       SGX_XF_FLIP_H, SGX_XF_FLIP_V, SGX_XF_CROP,
       SGX_XF_RESIZE, SGX_XF_ORIENT };

typedef struct {
    bool present;
    uint16_t orientation, flash;
    char make[32], model[48], software[48];
    char datetime[20], datetime_original[20];
    uint32_t exposure_num, exposure_den;
    uint32_t fnumber_num, fnumber_den;
    uint32_t focal_num, focal_den;
    uint32_t iso;
    int32_t width, height;
    bool has_gps;
    int32_t latitude_e7, longitude_e7;   /* 1e-7 deg (S/W negative) */
    int32_t altitude_cm;
} sgx_exif_t;

int (*gfx_image_save)(int src, const char *path, int kind, int quality);
int (*gfx_image_exif)(const char *path, sgx_exif_t *out);
int (*gfx_image_xform)(int src, unsigned op,
                       int32_t a, int32_t b, int32_t c, int32_t d);
```

- **`gfx_image_save(src, path, kind, quality)`**: `src` は FB（`SGX_GFX_FB`）・Bitmap（`SGX_GFX_BITMAP`）・画像ハンドルのいずれも指定可能。`kind < 0` なら拡張子から形式を自動判別します。
- **`gfx_image_exif(path, out)`**: ファイルから EXIF を読み取り `out` へ格納します（GPS 座標は `1e-7` 度、高度は cm）。
- **`gfx_image_xform(src, op, a, b, c, d)`**: 元画像を残したまま新しい画像ハンドルを返します。`CROP` は `(a, b)` から `c x d`、`RESIZE` は `a x b`（上限 4096、RGB555 は縮小＝面積平均／拡大＝双線形、CLUT は最近傍）、`ORIENT` は `a = 1..8` を正立へ変換します。

### 4.3 3 言語での対応とコード例

| 操作 | mruby | MicroPython | SG BASIC |
|---|---|---|---|
| 保存（FB/BM/Image） | `save(path, q=0, kind=-1)` | `save(path, q=0, kind=-1)` | `Save` / `BmSave` / `ImgSave(h, path$[,q,kind])` |
| EXIF 取得 | `Machine::Image.exif(path)` (Hash/nil) | `M.Image.exif(path)` (dict/None) | `ImgExif(path$, key$)` |
| 回転・反転 | `rotate(90/180/270)` / `flip_h` / `flip_v` | `rotate(...)` / `flip_h()` / `flip_v()` | `ImgRotate(h,deg)` / `ImgFlipH(h)` / `ImgFlipV(h)` |
| 切抜・拡縮・向き | `crop(x,y,w,h)` / `resize(w,h)` / `orient(n)` | `crop(...)` / `resize(...)` / `orient(n)` | `ImgCrop` / `ImgResize` / `ImgOrient` |

EXIF のキー名（Ruby/Python 共通、`BASIC` は文字列キーが文字列、数値キーが数値、`present`/`gps` は `0`/`1`）: `orientation`, `make`, `model`, `software`, `datetime`, `datetime_original`, `exposure`, `fnumber`, `focal`, `iso`, `flash`, `width`, `height`, `latitude`, `longitude`, `altitude`。

```ruby
# Ruby example: load with EXIF, resize, draw text with effects, save as lossless WebP
img = Machine::Image.load("A:/photo.jpg")
ex  = Machine::Image.exif("A:/photo.jpg")
puts "#{ex["model"]} #{ex["latitude"]},#{ex["longitude"]}" if ex && ex["latitude"]
sm  = img.resize(320, 240)
sm.font_file("ipa_gothic", 24).text_outline(0, 2).text_color(sm.rgb(255, 255, 0))
sm.text_out(10, 10, "SGNANO Alpha-3")
sm.save("A:/out.webp", 101, Machine::SAVE_WEBP)
sm.free; img.free
```

見本: `samples/ruby/gfx.rb`, `samples/python/gfx.py`, `samples/basic/gfx.bas`（6 形式の往復・EXIF・変形テスト込み）。
