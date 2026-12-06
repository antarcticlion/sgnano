// ローレゾグラフィック面（320x240、表示時は縦横2倍）
//
// 仕様は SPEC_lowres_2core.md §5。第5段階 S4 の時点では BG 2面のみ（オブジェクトは S6）。
//
// ---- 画素形式（CLUT7）----
//   1画素1バイト。bit7 = 透過（1 = 透過）、bit0-6 = 色番号（0..127）。
//   色番号0も透過ではない。128色すべて使える。
//
// ---- 表示されるモード ----
//   CLUT8 / CLUT4 / NONE。RGB555 では表示しない（帯域の都合。SPEC §2）。
//
// ---- データはすべて SRAM ----
//   描画中に PSRAM・フラッシュを参照しない。
#ifndef SGNANO_VIDEO_LOWRES_H
#define SGNANO_VIDEO_LOWRES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "video/vga.h"

#define LR_W 320u             // ローレゾの横幅
#define LR_H 240u             // 縦（表示ライン 2L / 2L+1 が ローレゾライン L）
#define LR_BUF 512u           // ラインバッファのエントリ数
#define LR_VIEW 64u           // 表示範囲は [LR_VIEW, LR_VIEW + LR_W)
#define LR_TILES_PER_LINE 41u // 320画素 + 端数 を覆うのに要るタイル数
#define LR_TRANSPARENT 0x80u  // 未確定 / 透過

#define LR_PATTERN_BYTES (128u * 1024u)
#define LR_PATTERN_UNITS                                                       \
    (LR_PATTERN_BYTES / 64u) // 2048（64バイト単位で番号を振る）
#define LR_MAP_W 64u
#define LR_MAP_H 64u
#define LR_MAP_PIX (LR_MAP_W * 8u) // 512（端で折り返す）
#define LR_PALETTES 64u
#define LR_MAX_PLANES                                                          \
    4u // BG の面の数の上限（2026-11-29、α3。SPEC_lowres_bg4.md。既定は 2 面のまま）
#define LR_COLORS 128u

// ---- マップエントリ（16bit、SPEC §5.5）----
// 【2026-10-31、ユーザー判断で B 案】32 ビット（タイル 11・反転 2・パレット 6、上の 13 ビットは空き）から 16 ビットへ。マップ 2 面が 32KB -> 16KB。
// BG から指せるのはタイル 1024 枚（パターンの先頭 64KB）・パレット 16 本まで（オブジェクトはこれまでどおりパターン全体・64 本）
typedef uint16_t lr_me_t;
#define LR_ME_TILE 0x03FFu  // bit0-9   タイル番号（64バイト単位、0..1023）
#define LR_ME_HFLIP 0x0400u // bit10    横反転
#define LR_ME_VFLIP 0x0800u // bit11    縦反転
#define LR_ME_PAL_SHIFT 12  // bit12-15 パレット番号（0..15）
#define LR_ME_PAL_MASK 0xF000u
#define LR_ME_TILES 1024u // BG から指せるタイルの数
#define LR_ME_PALS 16u    // BG から指せるパレットの数

static inline lr_me_t lr_map_entry(uint16_t tile, uint8_t pal, bool hflip,
                                   bool vflip) {
    return (
        lr_me_t)(((((uint32_t)tile & LR_ME_TILE) | (hflip ? LR_ME_HFLIP : 0u)) |
                  (vflip ? LR_ME_VFLIP : 0u)) |
                 (((uint32_t)pal & 0x0Fu) << LR_ME_PAL_SHIFT));
}

// ---- オブジェクト（OAM、SPEC §5.6）----
#define LR_OBJ_COUNT 128u

typedef struct {
    int16_t x;        // 画面左端 = 0
    int16_t y;        // 画面上端 = 0
    uint16_t pattern; // パターンRAM の64バイト単位の番号
    uint16_t attr;
    uint32_t attr2;
} lr_obj_t; // 12バイト

// attr
#define LR_OBJ_H_MASK 0x00FFu // bit0-7   高さ-1（1..256）
#define LR_OBJ_W_SHIFT 8      // bit8-9   幅（0=8, 1=16, 2=32, 3=64）
#define LR_OBJ_PRI_SHIFT                                                       \
    10 // bit10-11 優先度（0,1,2。3は予約で描画しない）。bit15 と組んで 5 段階（下の LR_OBJ_PRI_EXT）
#define LR_OBJ_HFLIP 0x1000u // bit12
#define LR_OBJ_VFLIP 0x2000u // bit13
#define LR_OBJ_SHOW 0x4000u  // bit14
// 【2026-11-29、α3（SPEC_lowres_bg4.md）】bit15 = 優先度の拡張の印。立っていれば優先度は 3 + bit10-11（0 -> 3、1 -> 4、2・3 は描画しない）。
// 立っていなければ従来どおり 0〜2（3 は描画しない）。12 バイトの形も bit0-14 の意味も変えない（既存のプログラムはそのまま）
#define LR_OBJ_PRI_EXT 0x8000u      // bit15
#define LR_PRI_N 5u                 // 優先度の段数（0〜4。数が大きいほど手前）
#define LR_PRI_NONE LR_PRI_N        // lr_obj_pri の「描画しない」
#define LR_OBJ_PAL_MASK 0x0000003Fu // attr2: bit0-5 パレット番号
extern lr_obj_t lr_oam[LR_OBJ_COUNT];

// ---- オブジェクトの回転・拡大縮小（2026-12-03）----
// attr2 の空きビットを使う。bit0-5 = パレット、bit6-13 = 回転（0..239、240..255 は 0 と同じ）、
// bit14-29 = 拡大率（16 ビット 2 の補数。0 = 1 倍、-32768 = 1/512、32767 = 512）。
// 古いプログラムは attr2 の上のビットを 0 のままにするので、今までどおり（等倍・回転なし）。
#define LR_OBJ_ROT_SHIFT 6
#define LR_OBJ_ROT_MASK 0x00003FC0u
#define LR_OBJ_SCALE_SHIFT 14
#define LR_OBJ_SCALE_MASK 0x3FFFC000u
#define LR_OBJ_ROT_STEPS 240u

static inline unsigned lr_obj_rot(uint32_t attr2) {
    return (((attr2 & LR_OBJ_ROT_MASK) >> LR_OBJ_ROT_SHIFT));
}
static inline int16_t lr_obj_scale(uint32_t attr2) {
    return ((int16_t)((attr2 & LR_OBJ_SCALE_MASK) >> LR_OBJ_SCALE_SHIFT));
}
static inline uint32_t lr_obj_attr2(uint8_t pal, unsigned rot, int scale) {
    return (((((uint32_t)pal & LR_OBJ_PAL_MASK) |
             (((uint32_t)rot & 0xFFu) << LR_OBJ_ROT_SHIFT)) |
            ((((uint32_t)(uint16_t)scale) << LR_OBJ_SCALE_SHIFT) &
             LR_OBJ_SCALE_MASK)));
}
static inline void lr_obj_set_transform(int i, unsigned rot, int scale) {
    if (((i < 0) || (i >= (int)LR_OBJ_COUNT)))
        return;
    const uint8_t pal = (uint8_t)(lr_oam[i].attr2 & LR_OBJ_PAL_MASK);
    lr_oam[i].attr2 = lr_obj_attr2(pal, rot, scale);
}
static inline void lr_obj_get_transform(int i, unsigned *rot, int *scale) {
    if (((i < 0) || (i >= (int)LR_OBJ_COUNT))) {
        if (rot)
            *rot = 0;
        if (scale)
            *scale = 0;
        return;
    }
    if (rot)
        *rot = lr_obj_rot(lr_oam[i].attr2);
    if (scale)
        *scale = lr_obj_scale(lr_oam[i].attr2);
}

// 回転・拡大縮小の逆写像（lr_obj_xf_update が作る。draw_obj と素朴版が読む）。
// 【2026-12-04】表には回転・拡大率・大きさだけで決まる値を置き、位置に依る値
// は描くときに OAM から出す（lr_obj_xf_bounds・lr_obj_xf_uv0）。表を作り直す
// のは attr の大きさ（ka）か attr2 の回転・拡大率（kb）が変わったときだけ。
// 強制開始（ライン割り込みの中）では kb だけ変わったものは作り直さず、前の
// 行列で描く（1 フレーム遅れ）。ox, oy は OAM の位置:
//   u = ku + m00*(x - ox) + m01*(L - oy)
//   v = kv + m10*(x - ox) + m11*(L - oy)
typedef struct {
    float m00, m01;
    float m10, m11;
    float rm00, rm10; // 1/m00・1/m10（0 のときは 0。走査線ごとの範囲の割り算を掛け算にする）
    int32_t fm00, fm10; // m00, m10（16.16 固定小数点。1 画素あたりの進み。描画のホットループ用）
    float ku, kv; // 左上を原点にしたときの u・v の基準（画素の中心）
    int16_t ib0, ib1, ib2, ib3; // 外接矩形（±1 の余白）の左上からの差
    uint32_t kb;                // 作ったときの attr2 の回転 + 拡大率
    uint16_t ka;                // 作ったときの attr の幅の符号 + 高さ-1
    bool kvalid;                // 作ってある
} lr_obj_xf_t;
extern lr_obj_xf_t *lr_obj_xf; // NULL = 未確保（描画は「変換なし」として扱う）
// 1 つのオブジェクトの行列などを作る（回転・拡大率・大きさが変わったとき）
bool lr_obj_xf_build(lr_obj_xf_t *x, const lr_obj_t *o, bool in_isr);

// attr の大きさの部分（幅の符号 + 高さ-1）
static inline uint16_t lr_obj_xf_ka(uint32_t attr) {
    return (uint16_t)((attr & ((3u << LR_OBJ_W_SHIFT) | LR_OBJ_H_MASK)));
}
// attr2 が回転・拡大縮小を求めているか（回転 1..239 か拡大率 0 以外）
static inline bool lr_obj_wants_xf(uint32_t attr2) {
    if (((attr2 & LR_OBJ_SCALE_MASK) != 0u))
        return true;
    const unsigned rot = lr_obj_rot(attr2);
    return (((rot != 0u) && (rot < LR_OBJ_ROT_STEPS)));
}
// i 番の OAM を回転・拡大縮小で描くなら表を、でなければ NULL（描画から呼ぶ）
static inline const lr_obj_xf_t *lr_obj_xf_of(unsigned i, const lr_obj_t *o) {
    const lr_obj_xf_t *const t = lr_obj_xf;
    if (((!t) || (!lr_obj_wants_xf(o->attr2))))
        return NULL;
    const lr_obj_xf_t *const x = (&t[i]);
    if (((!x->kvalid) || (x->ka != lr_obj_xf_ka(o->attr))))
        return NULL; // 作っていない・大きさが変わった（次のアプリ時間に作る）
    return x;
}
// 画面の外接矩形（±1 の余白、詰めない）
static inline void lr_obj_xf_bounds(const lr_obj_xf_t *x, const lr_obj_t *o,
                                    int *x0, int *x1, int *y0, int *y1) {
    *x0 = (((int)o->x + x->ib0));
    *x1 = (((int)o->x + x->ib1));
    *y0 = (((int)o->y + x->ib2));
    *y1 = (((int)o->y + x->ib3));
}
// ライン L の、画面の x = ox での u・v（u0 + m00*(x - ox) で進める）
static inline void lr_obj_xf_uv0(const lr_obj_xf_t *x, const lr_obj_t *o,
                                 unsigned L, float *u0, float *v0) {
    const float ly = (float)(((int)L - (int)o->y));
    *u0 = ((x->ku + (x->m01 * ly)));
    *v0 = ((x->kv + (x->m11 * ly)));
}

// attr から優先度（0〜4）。描画しないもの（従来の 3、拡張の 2・3）は LR_PRI_NONE
static inline unsigned lr_obj_pri(uint32_t a) {
    const unsigned b = (((a >> LR_OBJ_PRI_SHIFT) & 3u));
    if ((a & LR_OBJ_PRI_EXT))
        return (((b < 2u) ? (3u + b) : LR_PRI_NONE));
    return (((b < 3u) ? b : LR_PRI_NONE));
}
// pri は 0〜4（5 以上は描画しない形にする）
static inline uint16_t lr_obj_attr(uint16_t h, uint8_t w_code, uint8_t pri,
                                   bool hflip, bool vflip, bool show) {
    const uint32_t pe =
        (((pri < 3u) ? ((uint32_t)pri << LR_OBJ_PRI_SHIFT)
                     : ((pri < 5u) ? (LR_OBJ_PRI_EXT | ((uint32_t)(pri - 3u)
                                                        << LR_OBJ_PRI_SHIFT))
                                   : (3u << LR_OBJ_PRI_SHIFT))));
    return (uint16_t)(((((((h - 1u) & LR_OBJ_H_MASK) |
                          ((uint32_t)(w_code & 3u) << LR_OBJ_W_SHIFT)) |
                         pe) |
                        (hflip ? LR_OBJ_HFLIP : 0u)) |
                       (vflip ? LR_OBJ_VFLIP : 0u)) |
                      (show ? LR_OBJ_SHOW : 0u));
}

static inline void lr_obj_set(int i, int16_t x, int16_t y, uint16_t pattern,
                              uint8_t w_code, uint16_t h, uint8_t pri,
                              uint8_t pal, bool hflip, bool vflip, bool show);

// ---- 制御値（SPEC §5.10）----
typedef struct {
    bool enable; // ローレゾ面全体
    bool bg_enable
        [LR_MAX_PLANES]; // BG0（いちばん手前）〜 BG3（いちばん奥）。2026-11-29 から 4 面（α3）
    bool obj_enable; // オブジェクト全体（S6 で使う）
    bool m7; // M7 のアフィン面を有効にする（画面モード 8・9。2026-11-29）
    uint8_t m7_plane; // M7 がアフィン変換する BG 面（0〜3。2026-12-03、既定 0）
    uint16_t sx[LR_MAX_PLANES],
        sy[LR_MAX_PLANES]; // 面ごとのスクロール位置（0..511）
} lr_ctrl_t;

// ---- 表示資源（アプリ時間中だけ書き換えてよい。SPEC §3.3）----
// 【2026-10-03】**面として開いたときだけアリーナから取る**（SPEC_vram_alloc.md の P4）。
// 大きさは lr_open() の設定で選ぶ。ポインタなので、閉じているあいだは NULL（触らないこと）。
// 使う側の書き方（lr_pattern[i]、lr_map[plane][i]、lr_palette[pal][c]）は従来どおり。
extern uint8_t *lr_pattern; // [lr_pattern_bytes]。BG タイルとオブジェクトで共用
extern lr_me_t (
    *lr_map)[LR_MAP_W *
             LR_MAP_H]; // [lr_planes][ty*64 + tx]（16 ビット、2026-10-31）
extern uint16_t (
    *lr_palette)[LR_COLORS]; // [lr_palettes][色]。RGB() で作ったネイティブ形式
extern uint32_t lr_pattern_bytes; // いまの大きさ（閉じていれば 0）
extern uint16_t lr_pattern_units; // = lr_pattern_bytes / 64（タイル番号の上限）
extern uint8_t
    lr_planes; // BG の面数（0〜4。0 = BG 無し、起動バナーだけ。2026-11-27。3・4 は 2026-11-29、α3）
extern uint8_t lr_palettes; // パレットの本数（1..64）
extern lr_ctrl_t lr_ctrl;

// ---- 面の開閉（SPEC_vram_alloc.md §4・§9）----
// 範囲外の番号の扱い（§9.1）: 範囲外のタイルは全画素透過、範囲外のオブジェクトは描かない、
// パレット番号は本数-1 で頭打ち、BG の面数が1なら BG1 は描かない。
typedef struct {
    uint32_t pattern_bytes; // 32KB 刻み: 32/64/96/128KB
    uint8_t
        planes; // 0〜LR_MAX_PLANES（0 = BG 無しでマップを取らない。2026-11-27。3・4 は 2026-11-29）
    uint8_t palettes; // 1..64
} lr_config_t;
#define LR_CONFIG_DEFAULT ((lr_config_t){LR_PATTERN_BYTES, 2u, LR_PALETTES})
// この設定で開くのに要る SRAM の大きさ（見張りの語は含まない。コンパクションの要求用）
size_t lr_need_bytes(const lr_config_t *cfg);
// 開く。中身は「すべて透過・マップ0・灰色のパレット」。成功なら NULL。
// 同じ設定で開いていれば何もしない。違う設定なら断る（閉じてから開き直す）
const char *lr_open(const lr_config_t *cfg);
// 閉じる（中身は消える）。表示中（lr_ctrl.enable）なら断る
const char *lr_close(void);
bool lr_is_open(void);

static inline void lr_obj_set(int i, int16_t x, int16_t y, uint16_t pattern,
                              uint8_t w_code, uint16_t h, uint8_t pri,
                              uint8_t pal, bool hflip, bool vflip, bool show) {
    if (((i < 0) || (i >= (int)LR_OBJ_COUNT)))
        return;
    lr_oam[i].x = x;
    lr_oam[i].y = y;
    lr_oam[i].pattern = pattern;
    lr_oam[i].attr = lr_obj_attr(h, w_code, pri, hflip, vflip, show);
    lr_oam[i].attr2 = ((pal & LR_OBJ_PAL_MASK));
}

// ---- 初期化 ----
// 制御値と OAM を既定にして、既定の大きさ（128KB・2面・64本）で面を開く
void lr_init(void);

// 番号の数。0/1 は core0/core1 の描画用、2 は実機自己検証用（作業領域は 0 を借りる。計測は別）
#define LR_WORK_N 3u

// ---- 描画（render.c から両コアが呼ぶ。再入可能、作業領域はコアごと）----
// ローレゾライン L を描き、出力 out[320]（倍幅 RGB、透過は 0x80008000）まで作る。
void lr_render_pair(unsigned core, unsigned L);
// ラスタオペレーションリストの 1 ライン分 r を使って描く（r = NULL なら従来どおり）。
// r の CLUT はマップのパレット番号に足し、スクロールは lr_ctrl の sx/sy に足す（2026-10-28）。
void lr_render_pair_raster(unsigned core, unsigned L, const vga_raster_t *r);
// できた out を、表示ラインのスロット（640画素 = 320ワード）へ重ねる。
void lr_overlay(unsigned core, uint16_t *slot, vga_mode_t mode,
                uint32_t backdrop2);
// 出力の横の幾何（T6）。表示経路を作り直すときに render.c が呼ぶ。
//   view_w   … 表示する画素数（320 か 256）。ローレゾの x = 0..view_w-1 を出す
//   doubled  … true ならスロットの1ワードに1画素を2つ並べる（640幅のスロット）。
//              **320幅・256幅ネイティブのタイミングでは false**（横2倍は PIO が画素を保持して作る）
//   off_words… スロットのどのワードから書くか（左右の余白のぶん。31kHz の 256幅で 16）
void lr_set_geometry(unsigned view_w, bool doubled, unsigned off_words);
unsigned lr_output_words(void);
unsigned
lr_view_width(void); // いまの表示幅（画素、320 か 256。2026-11-29、ABI 5.22）

// フレームの初めに OAM の要約を作る（video_start_frame から、アプリ時間）。各ラインは要約に載ったものだけを調べる（2026-10-31）
void lr_frame_prepare(void);

// オブジェクトの回転・拡大縮小の表を作り直す（アプリ時間。lr_frame_prepare から呼ぶ）。
// OAM の attr2 を変えたら、次のフレームの頭までに 1 回呼ぶ。ホスト試験は描く前に呼ぶ。
void lr_obj_xf_update(void);
// 16 ビットの拡大率から倍率を返す（2^(9*s/32768)。表を 8 ビットの符号つきの番号で引き、
// 下位 8 ビットで補間する）。素朴版の参照もこれを使う。
float lr_obj_scale_from_s16(int16_t s);

// ---- 実機自己検証（SPEC §10.2）----
// いまの場面を、最適化された実装と素朴な実装の両方で全240ライン描いて突き合わせる。
// 戻り値は不一致の画素数（0 なら一致）。最初の不一致の位置を first_line / first_x に返す。
// **素朴版が非常に遅いので、表示を止めてから呼ぶこと。**
unsigned lr_selfcheck(unsigned *first_line, unsigned *first_x);
#define LR_SELFCHECK_NO_MEMORY 0xFFFFFFFFu // 受け場（1KB）を借りられなかった

// ---- 計測 ----
extern volatile uint32_t lr_max_us
    [LR_WORK_N]; // ローレゾ1ラインの描画＋変換に要した最大時間（コアごと）
extern volatile uint32_t
    lr_obj_line_max[LR_WORK_N]; // 1ローレゾラインに載ったオブジェクト数の最大値
extern volatile uint32_t
    lr_obj_range_err[LR_WORK_N]; // パターン範囲外で描画しなかったオブジェクト数
// ローレゾ1ラインの内訳（最大値、µs）。どこに時間がかかっているかの切り分け用
extern volatile uint32_t lr_t_init[LR_WORK_N]; // バッファの初期化 + OAM走査
extern volatile uint32_t lr_t_bg[LR_WORK_N];   // BG 2面
extern volatile uint32_t
    lr_t_m7[LR_WORK_N]; // うち M7 のアフィン面（BG0）の時間
extern volatile uint32_t lr_t_obj[LR_WORK_N]; // オブジェクト
extern volatile uint32_t lr_t_out[LR_WORK_N]; // 出力（倍幅RGB）への変換

// そのコアが直前に描いたローレゾラインが、表示範囲すべて不透明だったか。
// true なら下のレイヤ（FB）は完全に隠れるので、CLUT展開も背景色塗りも省ける。
bool lr_line_opaque(unsigned core);

#endif
