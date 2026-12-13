// ローレゾグラフィック面（SPEC_lowres_2core.md §5）。第5段階 S4: BG 2面。
//
// 合成は「手前から奥へ、横方向にまとめて」行う（1画素ずつ全レイヤを調べる方式はとらない）。
// ラインバッファを「すべて未確定」(0x80) で初期化し、各レイヤの画素 src を
//   - 既に確定している画素（bit7=0）はそのまま残す
//   - 未確定の画素には src を書く（src が透過なら未確定のまま）
// という規則で書き込む。4画素ずつ Cortex-M33 の DSP 命令で処理する。

#include "video/lowres.h"
#include "video/lowres_m7.h"
#include "video/lowres_ref.h"
#include "mem/vmem.h"

#include "pico/stdlib.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "hardware/structs/timer.h"
#ifndef SGNANO_HOST_TEST
#include "hardware/sync.h"
#endif

#if !defined(__ARM_FEATURE_SIMD32) && !defined(SGNANO_HOST_TEST)
#error "sadd8/sel が使えない。-march=armv8-m.main+fp+dsp でビルドすること"
#endif

// 【2026-10-31】合成の熱い部分はアセンブラ（lowres_m33.S、DSP 命令）。ホストの試しは C の版（下の C のまま）。
// QEMU の試し（scripts/test_dsp_asm.py、LR_TEST_BOTH）は両方を持ち、lr_use_asm で切り替えて 1 バイトずつ比べる。
// アセンブラの版は、未確定（透過）の画素の値そのもの（0x80 か 0x85 か）が C の版と違うことがある（オブジェクトの端の語）。
// どちらも透過なので出力は同じ（自己検証も透過どうしは同じと見る）
#if defined(LR_TEST_BOTH)
#define LR_HAVE_ASM 1
bool lr_use_asm = true;
#define USE_ASM (lr_use_asm)
#elif defined(SGNANO_HOST_TEST)
#define LR_HAVE_ASM 0
#define USE_ASM 0
#else
#define LR_HAVE_ASM 1
#define USE_ASM 1
#endif

#if LR_HAVE_ASM
#define LR_BGS                                                                 \
    (8u + LR_TILES_PER_LINE * 8u +                                             \
     8u) // BG の帯（前後に 8 バイトの透過の詰め物）
// cppcheck-suppress-begin unusedStructMember   // メンバーはアセンブラ（lrk_bg_fetch）が並びのまま読む
typedef struct {
    uint8_t *tp, *tq;
    const lr_me_t *mrow;
    const uint8_t *pattern;
    uint32_t tx, row8, units, pmax, pal_add;
} lrk_bgf_t;
// cppcheck-suppress-end unusedStructMember
void lrk_fill(uint32_t *p, uint32_t nwords, uint32_t v);
void lrk_bg_fetch(const lrk_bgf_t *a);
uint32_t lrk_blend(uint32_t *dpix, uint32_t *dpal, const uint8_t *spix,
                   const uint8_t *spal, uint32_t nwords);
uint32_t lrk_copy_first(uint32_t *dpix, uint32_t *dpal, const uint8_t *spix,
                        const uint8_t *spal, uint32_t nwords);
uint32_t lrk_out_dbl(const uint8_t *pix, const uint8_t *pal, uint32_t *out,
                     uint32_t ngroups, const uint16_t *palette);
uint32_t lrk_out_native(const uint8_t *pix, const uint8_t *pal, uint32_t *out,
                        uint32_t ngroups, const uint16_t *palette);
void lrk_ovl_none(uint32_t *d, const uint32_t *s, uint32_t n, uint32_t bd2);
void lrk_ovl_fb(uint32_t *d, const uint32_t *s, uint32_t n);
void lrk_copy32(uint32_t *d, const uint32_t *s, uint32_t n);

// OAM の要約（2026-10-31）: 見えるオブジェクト（表示・優先度 0〜2・横が画面に掛かる・パターンが範囲内）の番号と y・高さを、
// 優先度ごと・番号の昇順に。フレームの初め（video_start_frame、アプリ時間）に lr_frame_prepare が作り、各ラインはこれだけを調べる
// （以前は毎ライン 128 個を調べていて、ローレゾ 1 ラインの初期化の大半だった）。描画の途中に作り直しても安全なように、
// 描くときに今の OAM の y と高さ・パターンの範囲を確かめ直す（外れたものは描かない）
typedef struct {
    uint8_t start[LR_PRI_N],
        n[LR_PRI_N]; // 優先度ごと（2026-11-29 から 5 段階）
    uint8_t idx[LR_OBJ_COUNT];
    uint32_t yh[LR_OBJ_COUNT]; // y（下 16 ビット、符号つき）| 高さ << 16
} lr_dig_t;
#if defined(LR_TEST_BOTH)
static lr_dig_t lr_dig_store;
static lr_dig_t *lr_dig = (&lr_dig_store);
#else
static lr_dig_t *lr_dig; // lr_open で作業領域と一緒に取る
#endif
#endif

// 面を開いたときだけアリーナから取る（SPEC_vram_alloc.md の P4）
uint8_t *lr_pattern;
lr_me_t (*lr_map)[LR_MAP_W * LR_MAP_H];
uint16_t (*lr_palette)[LR_COLORS];
uint32_t lr_pattern_bytes;
uint16_t lr_pattern_units;
uint8_t lr_planes;
uint8_t lr_palettes;
lr_obj_t lr_oam[LR_OBJ_COUNT];
lr_ctrl_t lr_ctrl;
vga_raster_ext_t
    *volatile vga_raster_ext; // BG2・BG3 のラスタ（2026-11-29、α3。使うときだけ取る、vga.c）
vga_raster_t
    *volatile vga_raster; // 表示ラインごとの背景色・ローレゾの CLUT/スクロール（2026-10-28。2026-11-13 から使うときだけ取る、vga.c）

// サイン波テーブル（128 = 0）から、全表示ラインの sx を一括で書き換える（2026-10-28）。
// 毎フレーム phase を +1 して呼ぶと、波が 1 ラインずつ動く。clut / sy は触らない。
void vga_raster_wave(unsigned plane, const uint8_t *table, unsigned n,
                     unsigned phase) {
    if ((((plane >= LR_MAX_PLANES) || (!table)) || (!n)))
        return;
    if ((plane >= 2u)) { // BG2・BG3 は別の表（2026-11-29、α3）
        if ((!vga_raster_ext_ensure()))
            return;
        const unsigned q = ((plane - 2u));
        const uint8_t bx = (((plane == 2u) ? VGA_RASTER_LR2 : VGA_RASTER_LR3));
        for (unsigned y = 0; (y < VGA_V_ACTIVE); (y++)) {
            vga_raster_ext[y].sx[q] =
                (int16_t)((int)table[((phase + y) % n)] - 128);
            vga_raster_ext[y].flags |= bx;
        }
        return;
    }
    if ((!vga_raster_ensure()))
        return;
    for (unsigned y = 0; (y < VGA_V_ACTIVE); (y++))
        vga_raster[y].sx[plane] =
            (int16_t)((int)table[((phase + y) % n)] - 128);
    const uint8_t bit = ((plane ? VGA_RASTER_LR1 : VGA_RASTER_LR0));
    for (unsigned y = 0; (y < VGA_V_ACTIVE); (y++))
        vga_raster[y].flags |= bit;
}

volatile uint32_t lr_max_us[LR_WORK_N];
volatile uint32_t lr_obj_line_max[LR_WORK_N];
volatile uint32_t lr_obj_range_err[LR_WORK_N];
volatile uint32_t lr_t_init[LR_WORK_N], lr_t_bg[LR_WORK_N];
volatile uint32_t lr_t_m7[LR_WORK_N];
volatile uint32_t lr_t_obj[LR_WORK_N], lr_t_out[LR_WORK_N];

// コアごとの作業領域（SPEC §4.8: 関数内に static な作業領域を持たない）
typedef struct {
    uint8_t pix[LR_BUF] __attribute__((aligned(4))); // 画素（CLUT7）
    uint8_t pal[LR_BUF] __attribute__((aligned(4))); // パレット番号
    uint32_t out[LR_W];                              // 出力（倍幅 RGB）
    uint8_t obj_list
        [LR_PRI_N]
        [LR_OBJ_COUNT]; // このラインに載るOAM番号（優先度別、昇順。2026-11-29 から 5 段階）
    uint8_t obj_n[LR_PRI_N];
    bool opaque; // 表示範囲がすべて不透明
#if LR_HAVE_ASM
    uint8_t bgs[LR_BGS] __attribute__((
        aligned(4))); // BG の帯（画素）。詰め物は lr_open で 0x80 にする
    uint8_t bgp[LR_BGS] __attribute__((aligned(4))); // BG の帯（パレット番号）
#endif
} lr_work_t;

// 【2026-10-02】作業領域は2つだけ持つ。番号2（実機自己検証）は **[0] を借りる**。
// 自己検証は `vga_stop()` で両コアの描画を止めてから行うので、その間 [0] は誰も使わない。
// 計測カウンタ（lr_max_us[] など）は番号2のぶんも別に持つ（自己検証の遅い値で core0 の最大値を汚さないため）。
// これで約2.7KB 空く（T6 で .bss の手前の整列の詰め物が 4KB 増え、SRAM が溢れたための手当て）。
static lr_work_t *lr_work; // [2]。面と一緒にアリーナから取る
#define LR_WORK_OF(core) (&lr_work[(core) & 1u ? 1u : 0u])

// 外接矩形の端を -1..hi に詰める（整数）
static inline int16_t clamp_xf_i(int v, int hi) {
    if ((v <= -1))
        return -1;
    if ((v >= hi))
        return (int16_t)hi;
    return (int16_t)v;
}

// オブジェクトの回転・拡大縮小の表（アプリ時間に lr_obj_xf_update が作る。描画は読むだけ）。
// 実機は vmem から、ホスト試験は静的配列から取る。NULL のときは「変換なし」として扱う
// （ほかのモードでは SRAM を食わない）。
lr_obj_xf_t *lr_obj_xf;

// 拡大率の表（257 項目）。lr_obj_xf と一緒に 1 塊で取る。
static float *lr_obj_scale_tab;
static bool lr_obj_scale_tab_ready;
// 回転の cos / sin の表（240 段ずつ）。cosf / sinf をアプリ時間に 1 回だけ
// 呼んで作る（値は今までと同じ）。強制開始のときはライン割り込みの中で表を
// 作り直すので、そこで cosf / sinf を呼ばない（2026-12-04）
// 1 段ぶん: cos・sin・その逆数（0 のときは 0）・Q16 の cos・sin（fm00 と同じ）
typedef struct {
    float c, s, rc, rs;
    int32_t cq, sq;
} xf_rot_t;
static xf_rot_t *lr_obj_rot_tab;
static bool lr_obj_rot_tab_ready;

#ifdef SGNANO_HOST_TEST
static lr_obj_xf_t xf_host[LR_OBJ_COUNT];
static float scale_host[257];
static xf_rot_t rot_host[LR_OBJ_ROT_STEPS];
#endif

#ifndef SGNANO_HOST_TEST
static size_t lr_obj_xf_bytes(void) {
    return ((((sizeof(lr_obj_xf_t) * LR_OBJ_COUNT) + (sizeof(float) * 257u)) +
             (sizeof(xf_rot_t) * LR_OBJ_ROT_STEPS)));
}
#endif

#ifndef SGNANO_HOST_TEST
static void lr_obj_xf_free(void) {
    // 先に NULL にして描画から見えなくしてから返す（監査 M3）
    lr_obj_xf_t *const p = lr_obj_xf;
    lr_obj_xf = NULL;
    __dmb();
    if (p)
        vmem_free(p);
    lr_obj_scale_tab = NULL;
    lr_obj_scale_tab_ready = false;
    lr_obj_rot_tab = NULL;
    lr_obj_rot_tab_ready = false;
}
#endif

// 表が無ければ取る。取れなければ NULL のまま（描画は変換なしになる）。成功なら true。
static bool lr_obj_xf_ensure(void) {
    if (lr_obj_xf)
        return true;
#ifdef SGNANO_HOST_TEST
    lr_obj_xf = xf_host;
    lr_obj_scale_tab = scale_host;
    lr_obj_rot_tab = rot_host;
#else
    uint8_t *p = vmem_alloc(lr_obj_xf_bytes(), 4, VMEM_PLANE, "obj xform");
    if ((!p))
        return false;
    // 中身を消してから公開する（描画が消える前の表を読まないように。監査 M3）
    memset(p, 0, (sizeof(lr_obj_xf_t) * LR_OBJ_COUNT));
    lr_obj_scale_tab =
        (float *)(void *)(p + (sizeof(lr_obj_xf_t) * LR_OBJ_COUNT));
    lr_obj_rot_tab = (xf_rot_t *)(void *)(lr_obj_scale_tab + 257);
    lr_obj_scale_tab_ready = false;
    lr_obj_rot_tab_ready = false;
    __dmb();
    lr_obj_xf = (lr_obj_xf_t *)(void *)p;
    return true;
#endif
    memset(lr_obj_xf, 0, (sizeof(lr_obj_xf_t) * LR_OBJ_COUNT));
    lr_obj_scale_tab_ready = false;
    lr_obj_rot_tab_ready = false;
    return true;
}

static void lr_obj_rot_tab_init(void) {
    if (lr_obj_rot_tab_ready)
        return;
    for (unsigned r = 0; (r < LR_OBJ_ROT_STEPS); (r++)) {
        const float th =
            (((float)r * (6.28318530718f / (float)LR_OBJ_ROT_STEPS)));
        const float c = cosf(th), sn = sinf(th);
        xf_rot_t *const t = (&lr_obj_rot_tab[r]);
        t->c = c;
        t->s = sn;
        t->rc = (((c != 0.0f) ? (1.0f / c) : 0.0f));
        t->rs = (((sn != 0.0f) ? (1.0f / sn) : 0.0f));
        t->cq = (int32_t)(c * 65536.0f);
        t->sq = (int32_t)(sn * 65536.0f);
    }
    lr_obj_rot_tab_ready = true;
}

// floorf / ceilf のあと clamp_xf_edge に渡すのと同じ値を、ライブラリを
// 呼ばずに出す（v は clamp で -1..LR_W に収まるので、大きい値は先に詰める）
static inline float xf_floor(float v) {
    if ((v < -1.0e6f))
        return -1.0e6f;
    if ((v > 1.0e6f))
        return 1.0e6f;
    const int32_t i = (int32_t)v;
    return (float)((((float)i > v) ? (i - 1) : i));
}
static inline float xf_ceil(float v) {
    if ((v < -1.0e6f))
        return -1.0e6f;
    if ((v > 1.0e6f))
        return 1.0e6f;
    const int32_t i = (int32_t)v;
    return (float)((((float)i < v) ? (i + 1) : i));
}

static void lr_obj_scale_tab_init(void) {
    if (lr_obj_scale_tab_ready)
        return;
    for (int i = 0; (i <= 256); (i++)) {
        const float s = (((float)(i - 128) * 256.0f)); // -32768..32768
        lr_obj_scale_tab[i] = powf(2.0f, ((9.0f * s) / 32768.0f));
    }
    lr_obj_scale_tab_ready = true;
}

float lr_obj_scale_from_s16(int16_t s) {
    if ((!lr_obj_scale_tab))
        return 1.0f; // 表がまだ（回転・拡大縮小の表を取る前。監査 M3）
    lr_obj_scale_tab_init();
    const uint16_t u = (uint16_t)s;
    const int hi = (int)(int8_t)(u >> 8); // -128..127
    const unsigned lo = ((u & 0xFFu));
    const float a = lr_obj_scale_tab[(hi + 128)];
    const float b = lr_obj_scale_tab[(hi + 129)];
    return ((a + (((b - a) * (float)lo) * (1.0f / 256.0f))));
}

// 非整列アクセス（SPEC §12: LDRD/LDM/STM や memcpy は非整列に使わない）。
// packed 構造体経由にすると GCC は単一の LDR/STR を出す。C としての未定義動作も避けられる。
typedef struct {
    uint32_t v;
} __attribute__((packed, may_alias)) u32_ua_t;
#define LD32U(p) (((const u32_ua_t *)(const void *)(p))->v)
#define ST32U(p, x) ((((u32_ua_t *)(void *)(p))->v) = (x))

// 4画素のうち、まだ確定していない画素があるか（bit7=1 が未確定）
static inline bool __not_in_flash_func(need4)(const uint8_t *p) {
    return (((((const uint32_t *)(const void *)p)[0] & 0x80808080u) != 0u));
}

// 4画素ぶんの合成（SPEC §5.7）。
// sadd8 は符号付きバイト加算の結果が 0 以上のとき GE=1 になる。dst + 0 >= 0 は dst の bit7=0
// （= 確定済み）と同値。GE フラグは別々のアセンブラ文の間で保たれる保証がないので、
// sadd8 と 2つの sel は必ず1つの asm 文にまとめる（SPEC §12）。
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static inline void __not_in_flash_func(lr_blend4)(uint8_t *pix, uint8_t *pal,
                                                  uint32_t src,
                                                  uint32_t palx4) {
    const uint32_t d = LD32U(pix), pd = LD32U(pal);
#ifdef SGNANO_HOST_TEST
    // ホスト試験用（scripts/test_lowres_c.py）。上の asm と同じ意味の移植可能な実装
    uint32_t o = 0, op = 0;
    for (unsigned k = 0; (k < 4); (k++)) {
        const uint32_t db = (((d >> (k * 8)) & 0xFFu));
        const bool keep = (((db & 0x80u) == 0)); /* 確定済みは残す */
        const uint32_t vb = ((keep ? db : ((src >> (k * 8)) & 0xFFu)));
        const uint32_t pb =
            ((keep ? ((pd >> (k * 8)) & 0xFFu) : ((palx4 >> (k * 8)) & 0xFFu)));
        o |= ((vb << (k * 8)));
        op |= ((pb << (k * 8)));
    }
#else
    uint32_t t, o, op;
    __asm volatile(
        "sadd8 %[t],  %[d],  %[z]\n\t" /* dst の確定済みバイトで GE=1 */
        "sel   %[o],  %[d],  %[s]\n\t" /* GE=1 -> dst を残す、GE=0 -> src を書く */
        "sel   %[op], %[pd], %[px]\n\t" /* 同じ GE でパレット番号も選ぶ */
        : [t] "=&r"(t), [o] "=&r"(o), [op] "=&r"(op)
        : [d] "r"(d), [z] "r"(0u), [s] "r"(src), [pd] "r"(pd), [px] "r"(palx4)
        : "cc");
#endif
    ST32U(pix, o);
    ST32U(pal, op);
}

// first = その行で最初に描く層（受け場を埋めていない。アセンブラの版だけ）
// 戻り値 = 重ねたあとの未確定の印（0 なら全部確定。C の版はいつも 1）
static uint32_t __not_in_flash_func(lr_draw_bg)(lr_work_t *w, unsigned core,
                                                unsigned plane, unsigned L,
                                                const vga_raster_t *r,
                                                const vga_raster_ext_t *re,
                                                bool first) {
    // そのラインの補正（r が NULL、またはこの面の指定が無ければグローバルの値のまま）。BG2・BG3 は re（2026-11-29）
    uint32_t sx = lr_ctrl.sx[plane], sy = lr_ctrl.sy[plane], pal_add = 0;
    if ((plane < 2u)) {
        if ((r && (r->flags & (plane ? VGA_RASTER_LR1 : VGA_RASTER_LR0)))) {
            sx = (((uint32_t)((int32_t)sx + r->sx[plane]) & (LR_MAP_PIX - 1u)));
            sy = (((uint32_t)((int32_t)sy + r->sy[plane]) & (LR_MAP_PIX - 1u)));
            pal_add = r->clut[plane];
        }
    } else if ((re && (re->flags &
                       ((plane == 2u) ? VGA_RASTER_LR2 : VGA_RASTER_LR3)))) {
        const unsigned q = ((plane - 2u));
        sx = (((uint32_t)((int32_t)sx + re->sx[q]) & (LR_MAP_PIX - 1u)));
        sy = (((uint32_t)((int32_t)sy + re->sy[q]) & (LR_MAP_PIX - 1u)));
        pal_add = re->clut[q];
    }
    // 【2026-11-29】画面モード 8・9: 選んだ BG 面だけアフィン変換（SPEC_lowres_m7.md）。
    // sx/sy は使わない（表が正）。ラスタの clut は足す。【2026-12-03】面は lr_ctrl.m7_plane。
    if (((plane == lr_ctrl.m7_plane) && lr_ctrl.m7)) {
        const uint32_t t0 = timer_hw->timerawl;
        const bool rest = lr_m7_draw_line(
            (&w->pix[LR_VIEW]), (&w->pal[LR_VIEW]), plane, L, pal_add, first);
        const uint32_t t1 = timer_hw->timerawl;
        if (((t1 - t0) > lr_t_m7[core]))
            lr_t_m7[core] = ((t1 - t0));
        return ((rest ? 1u : 0u));
    }
    const uint32_t my = ((((uint32_t)L + sy) & (LR_MAP_PIX - 1u)));
    const uint32_t ty = ((my >> 3)), row = ((my & 7u));
    const uint32_t mx = ((sx & (LR_MAP_PIX - 1u)));
    const uint32_t tx = ((mx >> 3)), fine = ((mx & 7u));

    const lr_me_t *const mrow = (&lr_map[plane][(ty * LR_MAP_W)]);
    const uint32_t units =
        lr_pattern_units; // 範囲外の番号の扱い（SPEC_vram_alloc.md §9.1）
    const uint32_t pmax = ((lr_palettes - 1u));
#if LR_HAVE_ASM
    if (USE_ASM) {
        // 帯を作り（タイル 41 枚）、書き先を 4 バイト境界にそろえて重ねる。書き先の語 m は画素 56 + 4m、帯の位置 4m + fine
        const lrk_bgf_t a = {
            ((w->bgs + 8)), ((w->bgp + 8)), mrow, lr_pattern, tx,
            ((row * 8u)),   units,          pmax, pal_add};
        lrk_bg_fetch((&a));
        uint32_t *const dp = (uint32_t *)(void *)(&w->pix[(LR_VIEW - 8u)]),
                        *const dq =
                            (uint32_t *)(void *)(&w->pal[(LR_VIEW - 8u)]);
        return (
            (first
                 ? lrk_copy_first(dp, dq, (w->bgs + fine), (w->bgp + fine), 84u)
                 : lrk_blend(dp, dq, (w->bgs + fine), (w->bgp + fine), 84u)));
    }
#else
    (void)first;
#endif
    uint8_t *pix =
        (&w->pix[(LR_VIEW - fine)]); // fine != 0 なら4バイト境界からずれる
    uint8_t *pal = (&w->pal[(LR_VIEW - fine)]);

    for (unsigned i = 0; (i < LR_TILES_PER_LINE); (i++)) {
        const uint32_t e =
            mrow[((tx + i) & (LR_MAP_W - 1u))]; // 16 ビットのます（2026-10-31）
        if (((e & LR_ME_TILE) >= units))
            continue; // 範囲外のタイルは全画素透過（描かない）
        const uint32_t r = (((e & LR_ME_VFLIP) ? (7u - row) : row));
        // タイルは64バイト単位、1行8バイトなので読み出し元は必ず4バイト境界
        const uint32_t *src = (const uint32_t *)(const void *)(&lr_pattern[(
            ((e & LR_ME_TILE) * 64u) + (r * 8u))]);
        uint32_t s0 = src[0], s1 = src[1];
        if ((e & LR_ME_HFLIP)) { // 8バイトを左右逆順にする
            const uint32_t t = __builtin_bswap32(s1);
            s1 = __builtin_bswap32(s0);
            s0 = t;
        }
        uint32_t pn = ((((e & LR_ME_PAL_MASK) >> LR_ME_PAL_SHIFT) + pal_add));
        if ((pn > pmax))
            pn = pmax; // パレットは本数-1 で頭打ち
        const uint32_t px4 = ((pn * 0x01010101u));
        for (unsigned k = 0; (k < 8u); (k += 4u)) {
            const uint32_t s = ((k ? s1 : s0));
            if (need4(((pix + (i * 8u)) + k)))
                lr_blend4(((pix + (i * 8u)) + k), ((pal + (i * 8u)) + k), s,
                          px4);
        }
    }
    return 1u;
}

// ---- オブジェクト（SPEC §5.6）----
// このローレゾラインに載るものを、優先度ごとに OAM 番号の昇順で集める。
// OAM の走査は1ラインにつき1回だけ（§5.7）。
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static void __not_in_flash_func(build_obj_lists)(lr_work_t *w, unsigned core,
                                                 unsigned L) {
    for (unsigned k = 0; (k < LR_PRI_N); (k++))
        w->obj_n[k] = 0;
    for (unsigned i = 0; (i < LR_OBJ_COUNT); (i++)) {
        const lr_obj_t *const o = (&lr_oam[i]);
        const uint32_t a = o->attr;
        if ((!(a & LR_OBJ_SHOW)))
            continue;
        const unsigned pri = lr_obj_pri(a);
        if ((pri >= LR_PRI_N))
            continue; // 描画しない（従来の 3、拡張の 2・3）
        const unsigned h = (((a & LR_OBJ_H_MASK) + 1u));
        const lr_obj_xf_t *const x = lr_obj_xf_of(i, o);
        const unsigned wb = ((8u << ((a >> LR_OBJ_W_SHIFT) & 3u)));
        const bool xf = ((x != NULL));
        int y0 = (int)o->y, y1 = ((((int)o->y + (int)h) - 1));
        if (xf) {
            int x0, x1;
            lr_obj_xf_bounds(x, o, (&x0), (&x1), (&y0), (&y1));
        }
        if ((((int)L < y0) || ((int)L > y1)))
            continue; // このラインには載らない
        if (((!xf) && ((o->x <= (-(int)wb)) || (o->x >= (int)LR_W))))
            continue; // 画面の外（回転・拡大縮小するものは外接矩形で見る）
        if (((((uint32_t)o->pattern * 64u) + (h * wb)) > lr_pattern_bytes)) {
            lr_obj_range_err[core]++; // パターンRAMからはみ出す
            continue;
        }
        w->obj_list[pri][(w->obj_n[pri]++)] = (uint8_t)i;
    }
    unsigned n = 0;
    for (unsigned k = 0; (k < LR_PRI_N); (k++))
        n += w->obj_n[k];
    if ((n > lr_obj_line_max[core]))
        lr_obj_line_max[core] = n;
}

#if LR_HAVE_ASM
// フレームの初めに OAM の要約を作る（アプリ時間。video_start_frame から）
void lr_frame_prepare(void) {
    lr_m7_frame_prepare(); // M7 の表の入れ替え（表が無ければ何もしない）
    lr_obj_xf_update();    // オブジェクトの回転・拡大縮小の表（2026-12-03）
    lr_dig_t *const d = lr_dig;
    if (((!d) || (!lr_pattern)))
        return;
    unsigned k = 0;
    for (unsigned pri = 0; (pri < LR_PRI_N); (pri++)) {
        d->start[pri] = (uint8_t)k;
        for (unsigned i = 0; (i < LR_OBJ_COUNT); (i++)) {
            const lr_obj_t *const o = (&lr_oam[i]);
            const uint32_t a = o->attr;
            if (((!(a & LR_OBJ_SHOW)) || (lr_obj_pri(a) != pri)))
                continue;
            const unsigned h = (((a & LR_OBJ_H_MASK) + 1u));
            const unsigned wb = ((8u << ((a >> LR_OBJ_W_SHIFT) & 3u)));
            const lr_obj_xf_t *const x = lr_obj_xf_of(i, o);
            if (((!x) && ((o->x <= (-(int)wb)) || (o->x >= (int)LR_W))))
                continue;
            if (((((uint32_t)o->pattern * 64u) + (h * wb)) > lr_pattern_bytes))
                continue;
            d->idx[k] = (uint8_t)i;
            if (x) {
                int x0, x1, y0, y1;
                lr_obj_xf_bounds(x, o, (&x0), (&x1), (&y0), (&y1));
                d->yh[k] =
                    (((uint16_t)clamp_xf_i(y0, (int)LR_H) |
                      ((uint32_t)(uint16_t)clamp_xf_i(y1, (int)LR_H) << 16)));
            } else
                d->yh[k] = (((uint16_t)o->y |
                            ((uint32_t)(uint16_t)((o->y + (int)h) - 1) << 16)));
            k++;
        }
        d->n[pri] = (uint8_t)(k - d->start[pri]);
    }
}

// このラインに載るものを要約から集める（毎ライン 128 個を調べない）
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static void __not_in_flash_func(build_obj_lists_dig)(lr_work_t *w,
                                                     unsigned core,
                                                     unsigned L) {
    const lr_dig_t *const d = lr_dig;
    unsigned total = 0;
    for (unsigned pri = 0; (pri < LR_PRI_N); (pri++)) {
        unsigned n = 0;
        const unsigned s0 = d->start[pri], s1 = ((s0 + d->n[pri]));
        for (unsigned k = s0; (k < s1); (k++)) {
            const uint32_t yh = d->yh[k];
            const int y0 = (int16_t)(yh & 0xFFFFu);
            const int y1 = (int16_t)(yh >> 16);
            if ((((int)L >= y0) && ((int)L <= y1)))
                w->obj_list[pri][(n++)] = d->idx[k];
        }
        w->obj_n[pri] = (uint8_t)n;
        total += n;
    }
    if ((total > lr_obj_line_max[core]))
        lr_obj_line_max[core] = total;
}
#endif

// OAM の attr2 から、回転・拡大縮小の逆写像を作る（アプリ時間。フレームの頭に 1 回）。
// 変換しないオブジェクト（回転 0・拡大率 0）は on = false のまま。
// 表（+ 倍率表）は、変換が要るときだけ SRAM（vmem）に取る。要らなければ NULL のまま
// にして、ほかのモードで SRAM を食わない。
// 1 つのオブジェクトの行列・逆数・外接矩形の差・基準点の定数を作る（回転・
// 拡大率・大きさが変わったときだけ）。割り込みの中で拡大率の表がまだなら false
// 外接矩形の差を int16_t に入れる前に ±4096 に詰める（監査 H6）
static int16_t xf_i16(float v) {
    if ((v < -4096.0f))
        return -4096;
    if ((v > 4096.0f))
        return 4096;
    return (int16_t)v;
}
bool lr_obj_xf_build(lr_obj_xf_t *x, const lr_obj_t *o, bool in_isr) {
    if (((!lr_obj_rot_tab) || (!x) || (!o)))
        return false; // 表がまだ（監査 M3）
    const uint32_t a = o->attr;
    unsigned rot = lr_obj_rot(o->attr2);
    if ((rot >= LR_OBJ_ROT_STEPS))
        rot = 0; // 240..255 は 0 と同じ
    const int16_t s16 = lr_obj_scale(o->attr2);
    const unsigned w = ((8u << ((a >> LR_OBJ_W_SHIFT) & 3u)));
    const unsigned h = (((a & LR_OBJ_H_MASK) + 1u));
    const float cx = (((float)w * 0.5f)), cy = (((float)h * 0.5f));
    const xf_rot_t *const t = (&lr_obj_rot_tab[rot]);
    if ((s16 == 0)) {
        // 等倍（ふつう）: 表を写すだけ。外接矩形の広がりは Q16 の整数で
        // E2 = |cos|*w + |sin|*h（= 2 * 広がり、Q16）。浮動小数の比較を使わない
        x->m00 = t->c;
        x->m01 = t->s;
        x->m10 = (-t->s);
        x->m11 = t->c;
        x->rm00 = t->rc;
        x->rm10 = (-t->rs);
        x->fm00 = t->cq;
        x->fm10 = (-t->sq);
        const int32_t ac = (((t->cq < 0) ? (-t->cq) : t->cq));
        const int32_t as = (((t->sq < 0) ? (-t->sq) : t->sq));
        const int32_t ex2 = ((((ac * (int32_t)w) + (as * (int32_t)h)) + 1));
        const int32_t ey2 = ((((as * (int32_t)w) + (ac * (int32_t)h)) + 1));
        // floor((w - E2) / 2) - 1、ceil((w + E2) / 2) + 1（Q17 から整数へ）
        x->ib0 = (int16_t)(((((int32_t)w << 16) - ex2) >> 17) - 1);
        x->ib1 = (int16_t)((-((-(((int32_t)w << 16) + ex2)) >> 17)) + 1);
        x->ib2 = (int16_t)(((((int32_t)h << 16) - ey2) >> 17) - 1);
        x->ib3 = (int16_t)((-((-(((int32_t)h << 16) + ey2)) >> 17)) + 1);
    } else {
        if ((in_isr && (!lr_obj_scale_tab_ready)))
            return false; // 拡大率の表がまだ（割り込みの中では作らない）
        lr_obj_scale_tab_init();
        const float c = t->c, sn = t->s;
        const float scale = lr_obj_scale_from_s16(s16);
        const float inv = ((1.0f / scale));
        x->m00 = ((c * inv));
        x->m01 = ((sn * inv));
        x->m10 = (((-sn) * inv));
        x->m11 = ((c * inv));
        x->rm00 = (((x->m00 != 0.0f) ? (1.0f / x->m00) : 0.0f));
        x->rm10 = (((x->m10 != 0.0f) ? (1.0f / x->m10) : 0.0f));
        x->fm00 = (int32_t)(x->m00 * 65536.0f);
        x->fm10 = (int32_t)(x->m10 * 65536.0f);
        const float ac = (((c < 0.0f) ? (-c) : c));
        const float as = (((sn < 0.0f) ? (-sn) : sn));
        const float ex = ((scale * ((ac * cx) + (as * cy))));
        const float ey = ((scale * ((as * cx) + (ac * cy))));
        // 【2026-12-04、監査 H6】高い倍率（約 512 倍）では差が int16_t を越えて負へ回り、
        // オブジェクトが消えた。画面（320x240）より十分広い ±4096 に詰めてから入れる
        x->ib0 = xf_i16(xf_floor(((cx - ex) - 1.0f)));
        x->ib1 = xf_i16(xf_ceil(((cx + ex) + 1.0f)));
        x->ib2 = xf_i16(xf_floor(((cy - ey) - 1.0f)));
        x->ib3 = xf_i16(xf_ceil(((cy + ey) + 1.0f)));
    }
    // 画面の画素の中心 (x + 0.5, L + 0.5) から逆写像する。オブジェクトの
    // 左上（ox, oy）を原点にして
    // u = cx + m00*(x - ox + 0.5 - cx) + m01*(L - oy + 0.5 - cy)
    //   = ku + m00*(x - ox) + m01*(L - oy)
    x->ku = (((cx - (x->m00 * (cx - 0.5f))) - (x->m01 * (cy - 0.5f))));
    x->kv = (((cy - (x->m10 * (cx - 0.5f))) - (x->m11 * (cy - 0.5f))));
    return true;
}

// 表を作るのにかかった時間（µs。最大・直近）。強制開始のときはライン割り込みの中で
// 走るので、長いと表示の DMA が枯れる（2026-12-04、SWD で読む）
volatile uint32_t lr_obj_xf_us_max, lr_obj_xf_us_last, lr_obj_xf_us_isr_max;
static void lr_obj_xf_update_body(void);
static uint32_t lr_timer_us(void) {
    return timer_hw->timerawl;
}
void lr_obj_xf_update(void) {
    const uint32_t t0 = lr_timer_us();
    lr_obj_xf_update_body();
    const uint32_t dt = ((lr_timer_us() - t0));
    lr_obj_xf_us_last = dt;
    if ((dt > lr_obj_xf_us_max))
        lr_obj_xf_us_max = dt;
#ifndef SGNANO_HOST_TEST
    if (((__get_current_exception() != 0u) && (dt > lr_obj_xf_us_isr_max)))
        lr_obj_xf_us_isr_max = dt;
#endif
}
static void lr_obj_xf_update_body(void) {
    // 位置に依る値は描くときに出すので、ここは回転・拡大率・大きさが変わった
    // ものの作り直しだけ。割り込みの中（強制開始のライン割り込み）では SRAM を
    // 取らず、表も作らず、作り直すのは作っていないもの・大きさが変わったもの
    // だけ（kb だけ変わったものは前の行列で描く）
#ifndef SGNANO_HOST_TEST
    const bool in_isr = ((__get_current_exception() != 0u));
#else
    const bool in_isr = false;
#endif
    if ((!lr_obj_xf)) {
        if (in_isr)
            return;
        bool any = false;
        for (unsigned i = 0; (i < LR_OBJ_COUNT); (i++))
            if (((lr_oam[i].attr & LR_OBJ_SHOW) &&
                 lr_obj_wants_xf(lr_oam[i].attr2))) {
                any = true;
                break;
            }
        if (((!any) || (!lr_obj_xf_ensure())))
            return; // 変換が無い・SRAM が取れない（変換なしで描く）
    }
    if ((!lr_obj_rot_tab_ready)) {
        if (in_isr)
            return;
        lr_obj_rot_tab_init(); // 拡大率の表は拡大を使うときだけ（xf_build）
    }
    lr_obj_xf_t *const xf = lr_obj_xf;
    for (unsigned i = 0; (i < LR_OBJ_COUNT); (i++)) {
        const lr_obj_t *const o = (&lr_oam[i]);
        const uint32_t a = o->attr;
        if (((!(a & LR_OBJ_SHOW)) || (!lr_obj_wants_xf(o->attr2))))
            continue;
        lr_obj_xf_t *const x = (&xf[i]);
        const uint16_t ka = lr_obj_xf_ka(a);
        const uint32_t kb =
            ((o->attr2 & (LR_OBJ_ROT_MASK | LR_OBJ_SCALE_MASK)));
        if (((x->kvalid && (x->ka == ka)) && ((x->kb == kb) || in_isr)))
            continue; // 作ってある（割り込みの中は回転だけの違いを見逃す）
        x->kvalid = false; // 作っている間は描画が使わない
        __dmb();
        if ((!lr_obj_xf_build(x, o, in_isr)))
            continue;
        x->ka = ka;
        x->kb = kb;
        __dmb();
        x->kvalid = true;
    }
}

/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */

static void __not_in_flash_func(draw_obj_xf)(lr_work_t *w, const lr_obj_t *o,
                                             const lr_obj_xf_t *x, unsigned L,
                                             unsigned h, unsigned wb,
                                             uint32_t pn) {
    if (((((uint32_t)o->pattern * 64u) + (h * wb)) > lr_pattern_bytes))
        return;
    int xs0, xs1, ys0, ys1;
    lr_obj_xf_bounds(x, o, (&xs0), (&xs1), (&ys0), (&ys1));
    if ((((int)L < ys0) || ((int)L > ys1)))
        return; // このラインには掛からない（要約が古い）
    if ((xs0 < 0))
        xs0 = 0;
    if ((xs1 >= (int)LR_W))
        xs1 = (((int)LR_W - 1));
    if ((xs0 > xs1))
        return;

    // このラインで、逆写像 (u, v) がオブジェクトの範囲（少し余裕付き）に入る x の
    // 範囲だけを回す。u = u0 + m00*x, v = v0 + m10*x。外接矩形の角の空き画素を飛ばす。
    // 割り算をホットパスで呼ばないよう、1/m00・1/m10（rm00・rm10）で掛け算にする。
    // u0・v0 は画面の x = ox での値。範囲は ox からの相対（xr = x - ox）で出す
    float u0, v0;
    lr_obj_xf_uv0(x, o, L, (&u0), (&v0));
    const int ox = (int)o->x;
    xs0 -= ox;
    xs1 -= ox;
    const float ulo = -1.0f, uhi = (float)wb;
    const float vlo = -1.0f, vhi = (float)h;
    float lo = (float)xs0, hi = (float)xs1;
    float t;
    if ((x->m00 > 0.0f)) {
        t = (((ulo - u0) * x->rm00));
        if ((t > lo))
            lo = t;
        t = (((uhi - u0) * x->rm00));
        if ((t < hi))
            hi = t;
    } else if ((x->m00 < 0.0f)) {
        t = (((uhi - u0) * x->rm00));
        if ((t > lo))
            lo = t;
        t = (((ulo - u0) * x->rm00));
        if ((t < hi))
            hi = t;
    } else if (((u0 < ulo) || (u0 > uhi))) {
        return;
    }
    if ((x->m10 > 0.0f)) {
        t = (((vlo - v0) * x->rm10));
        if ((t > lo))
            lo = t;
        t = (((vhi - v0) * x->rm10));
        if ((t < hi))
            hi = t;
    } else if ((x->m10 < 0.0f)) {
        t = (((vhi - v0) * x->rm10));
        if ((t > lo))
            lo = t;
        t = (((vlo - v0) * x->rm10));
        if ((t < hi))
            hi = t;
    } else if (((v0 < vlo) || (v0 > vhi))) {
        return;
    }
    if ((lo > hi))
        return;
    int nxs0 = (int)(lo - 0.25f);
    int nxs1 = (int)(hi + 0.25f);
    if ((nxs0 < xs0))
        nxs0 = xs0;
    if ((nxs1 > xs1))
        nxs1 = xs1;
    if ((nxs0 > nxs1))
        return;

    const uint8_t *const pat = (&lr_pattern[((uint32_t)o->pattern * 64u)]);
    uint8_t *const pix = (&w->pix[LR_VIEW]);
    uint8_t *const pal = (&w->pal[LR_VIEW]);
    const uint32_t a = o->attr;
    const bool hf = (((a & LR_OBJ_HFLIP) != 0));
    const bool vf = (((a & LR_OBJ_VFLIP) != 0));
    // 逆写像は 16.16 固定小数点で進める（浮動小数点の加算と int への変換をホットループから除く）
    // 固定小数点の始まりは、素朴版（lowres_ref.c）と同じく外接矩形の左端（xs0）で作ってから、
    // 範囲を詰めた分（nxs0 - xs0）だけ整数で進める。nxs0 で作り直すと丸めの違いで 1 画素ずれうる（監査 M4）
    const int32_t dfu = x->fm00, dfv = x->fm10;
    int32_t fu = (int32_t)((u0 + (x->m00 * (float)xs0)) * 65536.0f);
    int32_t fv = (int32_t)((v0 + (x->m10 * (float)xs0)) * 65536.0f);
    fu += ((nxs0 - xs0) * dfu);
    fv += ((nxs0 - xs0) * dfv);
    nxs0 += ox; // ここから画面の x（相対から戻す）
    nxs1 += ox;
    for (int sx = nxs0; (sx <= nxs1); (sx++), (fu += dfu), (fv += dfv)) {
        if (((pix[sx] & 0x80u) == 0u))
            continue; // もう手前の層で確定している
        const int iu = ((fu >> 16)), iv = ((fv >> 16));
        if ((((unsigned)iu >= wb) || ((unsigned)iv >= h)))
            continue;
        unsigned row = (unsigned)iv, col = (unsigned)iu;
        if (vf)
            row = (((h - 1u) - row));
        if (hf)
            col = (((wb - 1u) - col));
        const uint8_t c = pat[((row * wb) + col)];
        if ((c & 0x80u))
            continue;
        pix[sx] = c;
        pal[sx] = (uint8_t)pn;
    }
}

/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */

static void __not_in_flash_func(draw_obj)(lr_work_t *w, unsigned idx,
                                          unsigned L) {
    const lr_obj_t *const o = (&lr_oam[idx]);
    const uint32_t a = o->attr;
    const unsigned h = (((a & LR_OBJ_H_MASK) + 1u));
    const unsigned wb = ((8u << ((a >> LR_OBJ_W_SHIFT) & 3u)));
    uint32_t pn = ((o->attr2 & LR_OBJ_PAL_MASK));
    if ((pn > (uint32_t)(lr_palettes - 1u)))
        pn = ((lr_palettes - 1u)); // パレットは本数-1 で頭打ち
    const lr_obj_xf_t *const x = lr_obj_xf_of(idx, o);
    if (x) {
        draw_obj_xf(w, o, x, L, h, wb, pn);
        return;
    }
    const int dy = (((int)L - (int)o->y));
    if (((dy < 0) || (dy >= (int)h)))
        return; // 途中で大きさ・位置が変わった（要約が古い）
    unsigned r = (unsigned)dy;
    if ((a & LR_OBJ_VFLIP))
        r = (((h - 1u) - r));

    const unsigned p0 =
        (unsigned)((int)LR_VIEW + (int)o->x); // x = -63..319 なので 1..383
    if ((((int)p0 < 1) || ((p0 + wb) > LR_BUF)))
        return; // 途中で x が変わった（要約が古い）

    // pattern*64 は64バイト境界、r*wb は8の倍数なので、読み出し元は必ず4バイト境界
    const uint8_t *const row =
        (&lr_pattern[(((uint32_t)o->pattern * 64u) + (r * wb))]);
    uint8_t *const pix = (&w->pix[p0]);
    uint8_t *const pal = (&w->pal[p0]);
    const uint32_t px4 = ((pn * 0x01010101u));
    const bool hf = (((a & LR_OBJ_HFLIP) != 0));
#if LR_HAVE_ASM
    if (USE_ASM) {
        // 要約はフレームの初めのものなので、今の OAM で確かめ直す（途中で書き換えられても範囲の外を読まない）
        if ((((((unsigned)((int)L - (int)o->y) >= h) || ((int)p0 < 1)) ||
              ((p0 + wb) > LR_BUF)) ||
             ((((uint32_t)o->pattern * 64u) + (h * wb)) > lr_pattern_bytes)))
            return;
        // 描くのは下の C の版（オブジェクトは 8〜16 画素が多く、アセンブラの部品は呼び出しとずらしの手間で C より遅かった。2026-10-31 実測）
    }
#endif

    // 8画素ずつ見る（2026-11-05、積み残し 7）。受け場が全部未確定なら合成せずに写す。
    // 受け場の一部でも確定していれば、4画素ずつ今までどおり合成する。ソースが全部透明な
    // 4画素は合成しない（bit7=1 のままなので、受け場も未確定のまま）。
    for (unsigned k = 0; (k < wb); (k += 8u)) {
        const uint32_t d0 = LD32U((pix + k)), d1 = LD32U(((pix + k) + 4u));
        if ((((d0 | d1) & 0x80808080u) == 0u))
            continue; // 8画素とも確定済み
        uint32_t s0, s1;
        if (hf) {
            s0 = __builtin_bswap32(LD32U((((row + wb) - 4u) - k)));
            s1 = __builtin_bswap32(LD32U((((row + wb) - 8u) - k)));
        } else {
            s0 = LD32U((row + k));
            s1 = LD32U(((row + k) + 4u));
        }
        if ((((d0 & d1) & 0x80808080u) ==
             0x80808080u)) { // 8画素とも未確定: そのまま写す
            ST32U((pix + k), s0);
            ST32U(((pix + k) + 4u), s1);
            ST32U((pal + k), px4);
            ST32U(((pal + k) + 4u), px4);
            continue;
        }
        if ((((d0 & 0x80808080u) != 0u) && ((s0 & 0x80808080u) != 0x80808080u)))
            lr_blend4((pix + k), (pal + k), s0, px4);
        if ((((d1 & 0x80808080u) != 0u) && ((s1 & 0x80808080u) != 0x80808080u)))
            lr_blend4(((pix + k) + 4u), ((pal + k) + 4u), s1, px4);
    }
}

/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */

static void __not_in_flash_func(draw_obj_list)(lr_work_t *w, unsigned pri,
                                               unsigned L) {
    const unsigned n = w->obj_n[pri];
    for (unsigned j = 0; (j < n); (j++))
        draw_obj(w, w->obj_list[pri][j], L);
}

// ---- 出力の横の幾何（T6）----
// 640幅のスロットでは1画素を2つ並べて広げる（倍幅）。
// 320幅・256幅ネイティブのタイミングでは PIO が画素を保持して横2倍にするので、
// **こちらで広げてはいけない**（広げると2倍の幅になってしまう）。1ワードに2画素を詰めて出す。
static bool lr_double = true;
static unsigned lr_view_w = LR_W; // 表示する画素数（320 か 256）
static unsigned lr_words = LR_W;  // スロットへ書くワード数
static unsigned lr_off = 0;       // スロットの書き始め（ワード）

void lr_set_geometry(unsigned view_w, bool doubled, unsigned off_words) {
    if ((view_w > LR_W))
        view_w = LR_W;
    view_w &= (~3u); // 4画素単位で変換するため
    lr_view_w = view_w;
    lr_double = doubled;
    lr_words = ((
        doubled ? view_w
                : (view_w / 2u))); // 倍幅なら1画素1ワード、等倍なら2画素1ワード
    lr_off = off_words;
}
unsigned lr_output_words(void) {
    return lr_words;
}
unsigned lr_view_width(void) {
    return lr_view_w;
}

static inline bool __not_in_flash_func(line_opaque)(const lr_work_t *w);

// 等倍の出力。1ワードに「左の画素 | 右の画素<<16」を詰める
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static void __not_in_flash_func(lr_to_out_native)(lr_work_t *w) {
    const uint8_t *const pix = (&w->pix[LR_VIEW]);
    const uint8_t *const pal = (&w->pal[LR_VIEW]);
    uint32_t *const out = w->out;
    const unsigned n = lr_view_w;
    for (unsigned i = 0, o = 0; (i < n); (i += 2), (o++)) {
        const uint32_t q0 = pix[i], q1 = pix[(i + 1)];
        const uint32_t c0 = (((q0 & 0x80u) ? 0x8000u : lr_palette[pal[i]][q0]));
        const uint32_t c1 =
            (((q1 & 0x80u) ? 0x8000u : lr_palette[pal[(i + 1)]][q1]));
        out[o] = ((c0 | (c1 << 16)));
    }
}

// 表示範囲の画素を出力（倍幅 RGB）へ変換する（SPEC §5.8.2）
/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static void __not_in_flash_func(lr_to_out)(lr_work_t *w) {
#if LR_HAVE_ASM
    if (USE_ASM) { // 不透明かどうかも同時に（lr_view_w が LR_W のとき）
        const uint32_t t = ((
            lr_double
                ? lrk_out_dbl((&w->pix[LR_VIEW]), (&w->pal[LR_VIEW]), w->out,
                              (lr_view_w / 4u), (&lr_palette[0][0]))
                : lrk_out_native((&w->pix[LR_VIEW]), (&w->pal[LR_VIEW]), w->out,
                                 (lr_view_w / 4u), (&lr_palette[0][0]))));
        w->opaque = (((t == 0u) && ((lr_view_w == LR_W) || line_opaque(w))));
        return;
    }
#endif
    if ((!lr_double)) {
        lr_to_out_native(w);
        return;
    }
    const uint8_t *const pix =
        (&w->pix[LR_VIEW]); // LR_VIEW=64 は4の倍数なので境界は合う
    const uint8_t *const pal = (&w->pal[LR_VIEW]);
    uint32_t *const out = w->out;
    const unsigned n = lr_view_w;
    for (unsigned i = 0; (i < n); (i += 4)) {
        const uint32_t v = ((const uint32_t *)(const void *)(pix + i))[0];
        if (((v & 0x80808080u) ==
             0x80808080u)) { // 4画素とも透過ならまとめて印を書く
            out[i] = ((out[(i + 1)] =
                           ((out[(i + 2)] = ((out[(i + 3)] = 0x80008000u))))));
            continue;
        }
        for (unsigned k = 0; (k < 4); (k++)) {
            const uint32_t q = pix[(i + k)];
            if ((q & 0x80u)) {
                out[(i + k)] = 0x80008000u;
                continue;
            }
            const uint32_t c = lr_palette[pal[(i + k)]][q];
            out[(i + k)] = ((c | (c << 16))); // 横2倍
        }
    }
}

void __not_in_flash_func(lr_render_pair_raster)(unsigned core, unsigned L,
                                                const vga_raster_t *r) {
    lr_work_t *const w = LR_WORK_OF(core);
    const uint32_t t0 = timer_hw->timerawl;

    const bool obj = lr_ctrl.obj_enable;
#if LR_HAVE_ASM
    if ((obj && USE_ASM))
        build_obj_lists_dig(w, core, L);
    else
#endif
        if (obj)
        build_obj_lists(w, core, L);
    else
        for (unsigned k = 0; (k < LR_PRI_N); (k++))
            w->obj_n[k] = 0;
    // 【2026-11-29、α3（SPEC_lowres_bg4.md）】BG は 4 面まで・オブジェクトの優先度は 5 段階。
    // T = max(面数, 2) として、手前から奥へ: 優先度 T 以上の OBJ（大きい順）-> BG0 -> OBJ(T-1) -> BG1 -> OBJ(T-2) -> ... -> BG(T-1) -> OBJ(0)。
    // 面数が 2 以下なら OBJ(4,3,2) -> BG0 -> OBJ(1) -> BG1 -> OBJ(0) で、今までの 2 面（OBJ(2) -> BG0 -> OBJ(1) -> BG1 -> OBJ(0)）と同じ
    const unsigned np = lr_planes;
    const unsigned T = (((np > 2u) ? np : 2u));
    bool bgon[LR_MAX_PLANES];
    for (unsigned p = 0; (p < LR_MAX_PLANES); (p++))
        bgon[p] = ((
            (p < np) &&
            lr_ctrl
                .bg_enable[p])); // 面数より上の面は無い（2026-11-27 の 0 面も）
    // 最初に描く層が BG なら、受け場を埋めずにその BG をそのまま写す（アセンブラの版。2026-10-31）。どの面が最初かを先に決める
    int first_bg = -1;
    if (USE_ASM) {
        bool any = false;
        for (unsigned k = T; (k < LR_PRI_N); (k++))
            if (w->obj_n[k])
                any = true;
        for (unsigned p = 0; ((p < T) && (!any)); (p++)) {
            if (bgon[p]) {
                first_bg = (int)p;
                break;
            }
            if (w->obj_n[((T - 1u) - p)])
                any = true;
        }
    }
    if ((first_bg < 0)) {
        uint32_t *const p = (uint32_t *)(void *)w->pix; // すべて未確定にする
#if LR_HAVE_ASM
        if (USE_ASM)
            lrk_fill(p, (LR_BUF / 4u), 0x80808080u);
        else
#endif
            for (unsigned i = 0; (i < (LR_BUF / 4u)); (i++))
                p[i] = 0x80808080u;
    }
    // pal は未確定の画素では参照しないので初期化しない（SPEC §5.8）
    // BG2・BG3 のラスタ（別の表。本の表と同じ行の番号）
    const vga_raster_ext_t *re = NULL;
    {
        vga_raster_t *const rt = vga_raster;
        vga_raster_ext_t *const et = vga_raster_ext;
        if (((r && rt) && et))
            re = (&et[(r - rt)]);
    }

    const uint32_t t1 = timer_hw->timerawl;
    uint32_t t_bg = 0, t_obj = 0;

    // BG を重ねて全部確定したら、奥の層は見えないので描かない（アセンブラの版。2026-10-31）
    uint32_t a = timer_hw->timerawl, b;
    if (obj)
        for (unsigned k = LR_PRI_N; ((k--) > T);)
            draw_obj_list(w, k, L);
    b = timer_hw->timerawl;
    t_obj += ((b - a));
    a = b;
    for (unsigned p = 0; (p < T); (p++)) {
        if (bgon[p]) {
            const bool rest =
                ((lr_draw_bg(w, core, p, L, r, re, ((int)p == first_bg)) !=
                  0u)); // 0 = 重ねた範囲（表示範囲を含む）が全部確定
            b = timer_hw->timerawl;
            t_bg += ((b - a));
            a = b;
            if ((!rest))
                break;
        }
        if (obj)
            draw_obj_list(w, ((T - 1u) - p), L);
        b = timer_hw->timerawl;
        t_obj += ((b - a));
        a = b;
    }

    const uint32_t t2 = timer_hw->timerawl;
    if ((!USE_ASM))
        w->opaque = line_opaque(w);
    lr_to_out(w);
    const uint32_t t3 = timer_hw->timerawl;

    if (((t1 - t0) > lr_t_init[core]))
        lr_t_init[core] = ((t1 - t0));
    if ((t_bg > lr_t_bg[core]))
        lr_t_bg[core] = t_bg;
    if ((t_obj > lr_t_obj[core]))
        lr_t_obj[core] = t_obj;
    if (((t3 - t2) > lr_t_out[core]))
        lr_t_out[core] = ((t3 - t2));
    const uint32_t us = ((t3 - t0));
    if ((us > lr_max_us[core]))
        lr_max_us[core] = us;
}

// 表示範囲がすべて不透明か（オーバーレイの判定を省く）
static inline bool __not_in_flash_func(line_opaque)(const lr_work_t *w) {
    const uint32_t *const p =
        (const uint32_t *)(const void *)(&w->pix[LR_VIEW]);
    for (unsigned i = 0; (i < (LR_W / 4u)); (i++))
        if ((p[i] & 0x80808080u))
            return false;
    return true;
}

// ラスタリストを使わない従来の入口（ホスト試験・自己検証用）
void __not_in_flash_func(lr_render_pair)(unsigned core, unsigned L) {
#if LR_HAVE_ASM
    if (USE_ASM)
        lr_frame_prepare(); // 表示を始める前・自己検証（描画は止まっている）
#endif
    lr_render_pair_raster(core, L, NULL);
}

/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */

bool __not_in_flash_func(lr_line_opaque)(unsigned core) {
    return LR_WORK_OF(core)->opaque;
}

/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */

void __not_in_flash_func(lr_overlay)(unsigned core, uint16_t *slot,
                                     vga_mode_t mode, uint32_t backdrop2) {
    const lr_work_t *const w = LR_WORK_OF(core);
    const uint32_t *const out = w->out;
    uint32_t *const d =
        (((uint32_t *)(void *)slot + lr_off)); // 余白のぶん右へずらす
    const unsigned n = lr_words; // 倍幅なら view_w、等倍なら view_w/2 ワード
#if LR_HAVE_ASM
    if (USE_ASM) { // SADD16 + SEL で画素ごとに選ぶ（倍幅・等倍とも同じ）
        if (w->opaque)
            lrk_copy32(d, out, n);
        else if ((mode == VGA_MODE_NONE))
            lrk_ovl_none(d, out, n, backdrop2);
        else
            lrk_ovl_fb(d, out, n);
        return;
    }
#endif
    if (w->opaque) { // 全画素不透明なら判定なしで上書きする
        for (unsigned i = 0; (i < n); (i++))
            d[i] = out[i];
    } else if ((!lr_double)) {
        // 【2026-10-02 修正】等倍（320幅・256幅ネイティブ）は**1ワードに別々の2画素**が入る。
        // 下の倍幅の経路は「左右は同じ画素」を前提に下位の bit15 だけで判定しているので、
        // そのまま使うと、左が透過・右が不透明のワードで右の画素が消え（ドットが飛ぶ）、
        // 逆のワードでは右の透過画素が黒になっていた。**左右を別々に判定する。**
        // m = 透過の半分だけ 0xFFFF にしたマスク（bit15 / bit31 が透過の印）
        if ((mode == VGA_MODE_NONE)) {
            for (unsigned i = 0; (i < n); (i++)) {
                const uint32_t t = out[i];
                const uint32_t m = ((((t >> 15) & 0x00010001u) * 0xFFFFu));
                d[i] = (((t & (~m)) | (backdrop2 & m)));
            }
        } else {
            for (unsigned i = 0; (i < n); (i++)) {
                const uint32_t t = out[i];
                const uint32_t m = ((((t >> 15) & 0x00010001u) * 0xFFFFu));
                d[i] = (((t & (~m)) | (d[i] & m)));
            }
        }
    } else if ((mode == VGA_MODE_NONE)) {
        for (unsigned i = 0; (i < n); (i++))
            d[i] = (((out[i] & 0x8000u) ? backdrop2 : out[i]));
    } else {
        for (unsigned i = 0; (i < n); (i++))
            if ((!(out[i] & 0x8000u)))
                d[i] = out[i];
    }
}

// ---- 実機自己検証（SPEC §10.2）----
// いまの場面を SIMD 版と素朴版の両方で描き、全240ライン x 320画素の画素値と
// パレット番号を突き合わせる。**表示を止めてから呼ぶこと**（素朴版が非常に遅い）。
// 素朴版の受け場（画素とパレット番号、1KB）は使うときだけ PSRAM から借りる（2026-10-09、SRAM の .bss を減らすため。
// テスト用アプリの SRAM の空きは 1KB に満たない。検証の間は表示を止めているので、PSRAM を使っても取り合わない）。ホスト試験は静的に
#ifdef SGNANO_HOST_TEST
static uint8_t chk_buf[2u * LR_BUF] __attribute__((aligned(4)));
#else
#include "mem/appmem.h"
#endif

// テスト用アプリのキーでしか動かない関数はフラッシュに置く（FB を表示しない場面だけ。2026-10-09、
// SRAM が足りずテスト用アプリのローレゾ面が開けなくなったため）
#define FLASH_COLD __attribute__((section(".text.flashcold.lowres"), noinline))

FLASH_COLD unsigned lr_selfcheck(unsigned *first_line, unsigned *first_x) {
    unsigned bad = 0;
    if ((!lr_is_open()))
        return 0;
#ifdef SGNANO_HOST_TEST
    uint8_t *chk_pix = chk_buf;
#else
    uint8_t *chk_pix = app_alloc_psram_high((2u * LR_BUF), 4, "lr selfcheck");
    if ((!chk_pix))
        return LR_SELFCHECK_NO_MEMORY;
#endif
    uint8_t *chk_pal = ((chk_pix + LR_BUF));
    for (unsigned L = 0; (L < LR_H); (L++)) {
        lr_render_pair(2, L); // 最適化された実装（作業領域2）
        lr_render_line_naive(chk_pix, chk_pal, L); // 素朴な実装
        const uint8_t *ap = (&LR_WORK_OF(2)->pix[LR_VIEW]),
                      *aa = (&LR_WORK_OF(2)->pal[LR_VIEW]);
        const uint8_t *bp = (&chk_pix[LR_VIEW]), *ba = (&chk_pal[LR_VIEW]);
        for (unsigned x = 0; (x < LR_W); (x++)) {
            // 透過どうし（bit7）は値が違っても同じと見る（アセンブラの版はオブジェクトの端で 0x80 を書く。2026-10-31）
            const bool both_trans = (((ap[x] & 0x80u) && (bp[x] & 0x80u)));
            const bool ng =
                (((!both_trans) && ((ap[x] != bp[x]) ||
                                    ((!(bp[x] & 0x80u)) && (aa[x] != ba[x])))));
            if ((!ng))
                continue;
            if ((((!bad) && first_line) && first_x)) {
                *first_line = L;
                *first_x = x;
            }
            bad++;
        }
    }
#ifndef SGNANO_HOST_TEST
    app_free_psram(chk_pix);
#endif
    return bad;
}

// ============================ 面の開閉（SPEC_vram_alloc.md の P4）============================
bool lr_is_open(void) {
    return ((lr_pattern != NULL));
}

#ifndef SGNANO_HOST_TEST // 確保はホスト試験では行わない（試験側が静的な領域をつなぐ）
#include "mem/vmem.h"

// 取ったものを全部返す（途中で失敗したときと、閉じるときに使う）
static void lr_release(void) {
#if LR_HAVE_ASM
    lr_dig = NULL;
#endif
    lr_obj_xf_free(); // オブジェクト変形の表も返す（表示は止まっている）
    vmem_free(lr_work);
    lr_work = NULL;
    vmem_free(lr_palette);
    lr_palette = NULL;
    vmem_free(lr_map);
    lr_map = NULL;
    vmem_free(lr_pattern);
    lr_pattern = NULL;
    lr_pattern_bytes = 0;
    lr_pattern_units = 0;
    lr_planes = 0;
    lr_palettes = 0;
}

size_t lr_need_bytes(const lr_config_t *cfg) {
    if ((!cfg))
        return 0;
    return ((((((size_t)cfg->pattern_bytes +
                (((sizeof(lr_me_t) * LR_MAP_W) * LR_MAP_H) * cfg->planes)) +
               ((sizeof(uint16_t) * LR_COLORS) * cfg->palettes)) +
              (sizeof(lr_work_t) * 2u)) +
             sizeof(lr_dig_t)));
}

const char *lr_open(const lr_config_t *cfg) {
    const lr_config_t c = ((cfg ? (*cfg) : LR_CONFIG_DEFAULT));
    if ((((c.pattern_bytes < (16u * 1024u)) ||
          (c.pattern_bytes > LR_PATTERN_BYTES)) ||
         (c.pattern_bytes % (8u * 1024u))))
        return "pattern RAM must be 16..128 KB in 8 KB steps";
    // 【2026-11-27】0 = BG 無し（オブジェクトだけ。マップ 8KB を取らない）。起動バナーの星（SRAM が足りない時期）
    if ((c.planes > LR_MAX_PLANES))
        return "planes must be 0..4"; // 3・4 は 2026-11-29（α3、SPEC_lowres_bg4.md）
    if (((c.palettes < 1u) || (c.palettes > LR_PALETTES)))
        return "palettes must be 1..64";
    if (lr_is_open()) {
        if ((((c.pattern_bytes == lr_pattern_bytes) &&
              (c.planes == lr_planes)) &&
             (c.palettes == lr_palettes)))
            return NULL;
        return "the lowres plane is already open with another size (close it first)";
    }
    // 描画が前提にしている整列: パターンと作業領域は 32B（非整列アクセスの前提は 4B だが、配置で
    // pair_max が動くので 32B にそろえる）。マップとパレットは 4B
    lr_pattern = vmem_alloc(c.pattern_bytes, 32, VMEM_PLANE, "lowres pattern");
    lr_map =
        ((c.planes ? vmem_alloc(
                         (((sizeof(lr_me_t) * LR_MAP_W) * LR_MAP_H) * c.planes),
                         4, VMEM_PLANE, "lowres map")
                   : NULL));
    lr_palette = vmem_alloc(((sizeof(uint16_t) * LR_COLORS) * c.palettes), 4,
                            VMEM_PLANE, "lowres palette");
    lr_work = vmem_alloc(((sizeof(lr_work_t) * 2u) + sizeof(lr_dig_t)), 32,
                         VMEM_PLANE, "lowres work"); // OAM の要約も一緒に
    if (((((!lr_pattern) || (c.planes && (!lr_map))) || (!lr_palette)) ||
         (!lr_work))) {
        lr_release();
        return "not enough memory for the lowres plane";
    }
    lr_pattern_bytes = c.pattern_bytes;
    lr_pattern_units = (uint16_t)(c.pattern_bytes / 64u);
    lr_planes = c.planes;
    lr_palettes = c.palettes;
    for (unsigned i = 0; (i < lr_pattern_bytes); (i++))
        lr_pattern[i] = LR_TRANSPARENT;
    for (unsigned p = 0; (p < lr_planes); (p++))
        for (unsigned i = 0; (i < (LR_MAP_W * LR_MAP_H)); (i++))
            lr_map[p][i] = 0;
    // 既定のパレット: 黒からの灰色階調
    for (unsigned n = 0; (n < lr_palettes); (n++))
        for (unsigned k = 0; (k < LR_COLORS); (k++)) {
            const unsigned v = (((k * 31u) / (LR_COLORS - 1u)));
            lr_palette[n][k] = RGB(v, v, v);
        }
    memset(lr_work, 0, ((sizeof(lr_work_t) * 2u) + sizeof(lr_dig_t)));
#if LR_HAVE_ASM
    lr_dig = (lr_dig_t *)(void *)(&lr_work[2]);
    for (unsigned k = 0; (k < 2u);
         (k++)) { // BG の帯の前後の詰め物は透過（アセンブラの版）
        memset(lr_work[k].bgs, 0x80, sizeof lr_work[k].bgs);
    }
#endif
    // 面数より上の面は描かない。BG2・BG3 は開いたとき表示にする（BG0・BG1 は今までどおり、閉じる前の値のまま）
    for (unsigned p = 0; (p < LR_MAX_PLANES); (p++)) {
        if ((p >= lr_planes))
            lr_ctrl.bg_enable[p] = false;
        else if ((p >= 2u))
            lr_ctrl.bg_enable[p] = true;
    }
    return NULL;
}

const char *lr_close(void) {
    if ((!lr_is_open()))
        return NULL;
    if (lr_ctrl.enable)
        return "the lowres plane is shown (turn it off first)";
    lr_release();
    (void)lr_m7_close(); // M7 の表も返す（表示は止まっている）
    return NULL;
}

void lr_init(void) {
    lr_ctrl.enable = false;
    lr_ctrl.m7 = false;
    lr_ctrl.m7_plane = 0;
    for (unsigned p = 0; (p < LR_MAX_PLANES); (p++)) {
        lr_ctrl.bg_enable[p] = true;
        lr_ctrl.sx[p] = ((lr_ctrl.sy[p] = 0));
    }
    lr_ctrl.obj_enable = false;
    lr_obj_xf_free(); // オブジェクト変形の表（前の回の分）
    (void)lr_m7_close();
    for (unsigned i = 0; (i < LR_OBJ_COUNT); (i++))
        lr_oam[i].attr = 0; // 全部「表示しない」
    const lr_config_t def = LR_CONFIG_DEFAULT;
    const char *e = lr_open((&def));
    if (e)
        printf("[lr] %s\n", e);
}
#endif // SGNANO_HOST_TEST
