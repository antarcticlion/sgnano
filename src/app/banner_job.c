// 起動バナーの星（2026-11-16、ユーザーの依頼。設計は HANDOFF_banner_2026-11-16.md）。フラッシュ。
// ローレゾのオブジェクトで sgnano_remote のアイコンの星を出し、時計回りに回しながら右上から左下へ流す。
// 管理はギャラクシアン・ギャラガのジョブコントロールに倣う: 決まった数の枠が「いまの処理の関数」と作業場を持ち、
// 毎フレーム先頭から順に呼ぶ。ジョブは関数を差し替えて段を進め（生まれる -> 動く -> 消える）、NULL にして枠を返す。
// 枠 0 は生成役で、ほかの枠に星のジョブを生む。絵は scripts/make_banner_objs.py が作る src/app/banner_objs.inc
//
// 【2026-11-27 ユーザー指示】表示のために Core 0 にサブタスクを作り、負荷を分けて並列にする。
// - 星の動き（ジョブの計算）は Core 0 のサブタスク（c0task）が、表示のフレームの数（vga_frame_count）に合わせて進める。
//   以前はアプリのループ 1 周ごとに 1 フレームぶん進めていたので、ループが長くかかる（USB の列挙などで 25ms〜）と止まり、
//   速さが揺れてガクガクに見えた。いまは遅れた分のフレームをまとめて進める。
// - 結果（OAM に書く値）は SRAM の郵便受け（mbox、2 枚。書き終えた 1 枚を mbox_idx で指し替える）に出す。OAM へ写すのは
//   (1) アプリ時間（bjob_run、Core 1）と、(2) アプリが開始に間に合わないとき Core 0 のライン割り込みが強制で開始する直前
//   （video_forced_start_hook）。【2026-11-27 ユーザー指示: 画面表示は Core 0 を使う。Core 1 が詰まっても Core 0 なら詰まらない】
//   (2) が無いと、USB の列挙などで Core 1 のアプリのループが詰まる間（実測: 起動直後に 34 フレーム、列挙の 4 秒間は 83ms ごとに 3〜4
//   フレーム）星が止まり、ガクっと詰まって見えた。どちらも描画の始まる前（OAM を書いてよい間）に写す。
// - タイトルの「Ａ」の 4 つの向き（倍角の 8 セル x 4）も、始めにサブタスクが text_render_char で描いておく
//   （bjob_title）。アプリ時間は写すだけなので、8 セルが同じフレームでそろって替わる（ティアリングしない）。
// 【2026-12-04 ユーザー指示】画面モード 8 にし、星の向きはオブジェクトの
// 回転（ABI 5.32、240 段 = 1.5 度ずつ）で付ける。以前は 15 度ずつ回した絵
// を 12 枚（64,512 B）置き、24 段で絵を差し替えていた。いまは回していない
// 絵 1 枚（5,376 B）だけで、向きは OAM の attr2（lr_obj_set_transform）。
// パターン RAM は 64KB -> 32KB。
// 置き場（スタック・ジョブ・結果・「Ａ」）は PSRAM の 1 つの塊で、両方のコアからキャッシュの窓（0x11...）で触る
// （XIP のキャッシュは 2 つのコアで共有。キャッシュを通らない窓 0x15... と混ぜると食い違う）。
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "pico.h"
#include "pico/time.h"
#include "hardware/sync.h"
#include "hardware/xip_cache.h"
#include "app/banner_job.h"
#include "core0/c0task.h"
#include "mem/vmem.h"
#include "rtos/m33beatos.h"
#include "psram/psram.h"
#include "video/lowres.h"
#include "video/text.h"
#include "video/video.h"
#include "video/vga.h"

#include "app/banner_objs.inc"

typedef struct bjob bjob_t;
typedef void (*bjob_fn)(bjob_t *j);
struct bjob {
    bjob_fn fn;                 // NULL = 空き
    uint8_t obj;                // OAM の番号（= 枠の番号）
    uint8_t size;               // 64 / 32 / 16
    uint8_t rot; // 向き 0..239（1.5 度ずつ、時計回り）
    int32_t x, y;               // 左上（ローレゾの画素、16.16）
    int32_t vx, vy;             // 1 フレームの進み（16.16）
    uint32_t rot_q16, rot_step; // 向きの位相とその 1 フレームの進み（16.16）
    uint32_t wait;              // 生成役の待ち（フレーム）
    uint8_t pal;                // パレット（色）
};

#define BJ_MAX                                                                 \
    65u // 0 = 生成役、1..64 = 星（OAM 1..64。2026-11-16 ユーザー: 数を増やす）
#define BJ_STACK 2048u // サブタスクのスタック
#define BJ_CATCHUP                                                             \
    8u // 遅れたときにまとめて進めるフレームの上限（それより遅れたら捨てる）

typedef struct { // OAM に書く値（lr_obj_set の引数）
    int16_t x, y;
    uint16_t unit;
    uint8_t wcode, size, pri, pal;
    uint8_t rot, show; // rot = オブジェクトの回転（0..239）
} bj_obj_t;

typedef struct {
    uint8_t stack[BJ_STACK]; // 先頭に置く（8 バイト整列）
    bjob_t job[BJ_MAX];
    bj_obj_t out[BJ_MAX];  // Core 0 が計算した値（ここから mbox へ写して出す）
    volatile uint8_t stop; // 1 = 止まって（アプリから）
    volatile uint8_t title_ready; // 1 = 「Ａ」の 4 つの向きを描き終えた
    uint8_t title_n;              // 1 つの向きのセルの数
    text_cell_img_t title[4][BJOB_TITLE_CELLS];
    uint32_t rnd;
    unsigned live[3];   // 大きさごとの数（64 / 32 / 16）
    uint32_t sim_frame; // ここまで進めた表示のフレーム
    uint32_t n_frames, n_dropped,
        n_multi; // 進めたフレーム・遅れすぎて捨てたフレーム・2 フレーム以上まとめて進めた回数（終わりにログへ）
} bj_shared_t;

static bj_shared_t *B; // キャッシュの窓（0x11...）
static void *B_raw;    // pmem が返した番地（返すとき用）
static c0task_t *c0;
static bool on;
static bj_obj_t
    *mbox; // SRAM の郵便受け [2][BJ_MAX]（割り込みから読むので PSRAM にしない）
static volatile uint32_t mbox_seq; // 出した回数
static volatile uint8_t mbox_idx;  // 読んでよい 1 枚（0 / 1）
static volatile uint32_t applied_seq;
static volatile uint32_t n_applied, n_applied_c0,
    n_title; // OAM へ写した回数（うち Core 0 の強制開始で）・「Ａ」を描いたもので替えた回数
// 写した間隔（表示のフレーム）。3 フレーム以上あいたものを時刻つきで 16 件まで（2026-11-27、「ガクっと詰まる」の切り分け）
static uint32_t last_apply_frame, gap_max,
    gap_hist[5]; // 1 / 2 / 3 / 4〜7 / 8〜
static struct {
    uint32_t ms, gap;
} gap_log[16];
static unsigned gap_n;

static void forced_hook(void);
static void *to_cached(void *p) {
    return (void *)(((uintptr_t)p - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE);
}
static uintptr_t xoff(const void *c) {
    return (((uintptr_t)c - XIP_BASE));
}
static uint32_t lines(uint32_t n) {
    return ((((n + XIP_CACHE_LINE_SIZE) - 1u) &
             (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
}

static uint32_t xr(void) {
    uint32_t r = B->rnd;
    r ^= ((r << 13));
    r ^= ((r >> 17));
    r ^= ((r << 5));
    B->rnd = r;
    return r;
} // xorshift32（pico_rand は SRAM を食う）
static int32_t rr(int32_t lo, int32_t hi) {
    return ((lo + (int32_t)(xr() % (uint32_t)((hi - lo) + 1))));
}
static unsigned size_ix(unsigned s) {
    return (((s == 64u) ? 0u : ((s == 32u) ? 1u : 2u)));
}

// 大きさごと: 出る割合（%）・同時の上限・速さ（画素/秒）・優先度（2 が手前）。2026-11-16 ユーザー: 3 種とも同じ割合、
// 速いものも、数を増やす
static const struct {
    uint8_t size, pct, max;
    uint8_t vmin, vmax, pri, wcode;
} KIND[3] = {
    {64, 33, 12, 60, 200, 2, 3},
    {32, 33, 20, 40, 150, 1, 2},
    {16, 34, 32, 25, 110, 0, 1},
};

// OAM に書く値を、いま書いている置き場へ（OAM には書かない。アプリ時間に bjob_run が写す）
static void put(const bjob_t *j, bool show) {
    const unsigned base =
        (((j->size == 64u)
              ? BANNER_OBJ_UNIT_64
              : ((j->size == 32u) ? BANNER_OBJ_UNIT_32 : BANNER_OBJ_UNIT_16)));
    bj_obj_t *o = (&B->out[j->obj]);
    o->x = (int16_t)(j->x >> 16);
    o->y = (int16_t)(j->y >> 16);
    o->unit = (uint16_t)base; // 絵は 1 枚。向きは回転で付ける
    o->rot = j->rot;
    o->wcode = KIND[size_ix(j->size)].wcode;
    o->size = j->size;
    o->pri = KIND[size_ix(j->size)].pri;
    o->pal = j->pal;
    o->show = show;
}

static void star_move(bjob_t *j);
static void star_die(bjob_t *j) {
    put(j, false);
    if (B->live[size_ix(j->size)])
        B->live[size_ix(j->size)]--;
    j->fn = NULL;
}
static void star_move(bjob_t *j) {
    j->x += j->vx;
    j->y += j->vy;
    j->rot_q16 += j->rot_step;
    while ((j->rot_q16 >= 0x10000u)) {
        j->rot_q16 -= 0x10000u;
        j->rot = (uint8_t)((j->rot + 1u) % LR_OBJ_ROT_STEPS);
    }
    if ((((j->x >> 16) < (-(int32_t)j->size)) ||
         ((j->y >> 16) > (int32_t)LR_H))) {
        j->fn = star_die;
        return;
    }
    put(j, true);
}
// 生まれる: 画面の外の上の辺か右の辺から、左下 45 度（±15 度）へ。inside なら画面の中のどこか（始めのばらまき）
static void star_place(bjob_t *j, bool inside) {
    const unsigned k = size_ix(j->size);
    const int32_t s = j->size;
    if (inside) {
        j->x = ((rr(0, ((int32_t)LR_W - s)) << 16));
        j->y = ((rr(0, ((int32_t)LR_H - s)) << 16));
    } else if (((xr() % 560u) < 320u)) {
        j->x = ((rr(0, (int32_t)LR_W) << 16));
        j->y = (((-s) << 16));
        // 上の辺（320 : 右 240）
    } else {
        j->x = (((int32_t)LR_W << 16));
        j->y = ((rr((-s), (int32_t)LR_H) << 16));
    }
    // 速さと向き: 左下 45 度に ±15 度。cos / sin は 30〜60 度の表から（0.5〜0.866）
    static const uint16_t c_q12[7] = {
        3547, 3356, 3135, 2896,
        2633, 2353, 2048}; // cos(30..60 度、5 度ずつ) x 4096
    const unsigned a = ((xr() % 7u));
    const uint32_t v =
        video_per_second_q16((uint32_t)rr(KIND[k].vmin, KIND[k].vmax));
    j->vx = (-(int32_t)(((uint64_t)v * c_q12[a]) >> 12));
    j->vy = (int32_t)(((uint64_t)v * c_q12[(6u - a)]) >> 12);
    j->rot = (uint8_t)(xr() % LR_OBJ_ROT_STEPS);
    j->pal = (uint8_t)(xr() % ((lr_palettes < BJOB_PALETTES) ? lr_palettes
                                                             : BJOB_PALETTES));
    j->rot_q16 = 0;
    j->rot_step = video_per_second_q16(
        (uint32_t)rr(30, 200)); // 毎秒 30〜200 段（1.5 度ずつ。1 周 1.2〜8 秒）
}
static void star_init(bjob_t *j) {
    star_place(j, false);
    j->fn = star_move;
    put(j, true);
}
static bjob_t *free_slot(void) {
    for (unsigned i = 1; (i < BJ_MAX); (i++))
        if ((!B->job[i].fn))
            return (&B->job[i]);
    return NULL;
}
static int pick_size(void) {
    const unsigned r = ((xr() % 100u));
    unsigned k =
        (((r < KIND[0].pct) ? 0u
                            : ((r < (KIND[0].pct + KIND[1].pct)) ? 1u : 2u)));
    for (unsigned t = 0; (t < 3u); (t++), (k = (((k + 1u) % 3u))))
        if ((B->live[k] < KIND[k].max))
            return (int)k; // 上限なら別の大きさ
    return -1;
}
static void spawner(bjob_t *j) {
    if (j->wait) {
        j->wait--;
        return;
    }
    const int k = pick_size();
    bjob_t *s = (((k >= 0) ? free_slot() : NULL));
    if (s) {
        s->size = KIND[k].size;
        B->live[k]++;
        s->fn = star_init;
    }
    // 次は 0.03〜0.15 秒後: video_per_second_q16(n) は 1 フレームの「毎秒 n」の進みなので、その逆で秒をフレームに
    const uint32_t step =
        video_per_second_q16(100u); // 1 フレームで 1/100 秒の何倍か（16.16）
    const uint32_t cs = (uint32_t)rr(3, 15); // 1/100 秒（0.03〜0.15 秒）
    j->wait = ((step ? ((cs << 16) / step) : 6u));
}

// 1 フレームぶん進める（Core 0 のサブタスク）
static void step_frame(void) {
    for (unsigned i = 0; (i < BJ_MAX); (i++))
        if (B->job[i].fn)
            B->job[i].fn((&B->job[i]));
}
// 計算した値を郵便受けへ出す: 読んでいない方の 1 枚に書き終えてから指し替える。サブタスクは Core 0 の空きでしか走らず、
// 書く途中で描画に何百 µs も横取りされる。1 枚で「書いている途中の印」を立てる形だと、その間アプリも割り込みも写せず 1 フレーム飛んだ
static void publish(void) {
    if ((!mbox))
        return;
    const uint8_t w = (uint8_t)(mbox_idx ^ 1u);
    memcpy((mbox + ((size_t)w * BJ_MAX)), B->out, sizeof B->out);
    __dmb();
    mbox_idx = w;
    __dmb();
    mbox_seq++;
}

// Core 0 のサブタスク: 「Ａ」を描いてから、表示のフレームが進むたびに星を進めて出す
static void c0_main(void *arg) {
    (void)arg;
    // タイトルの「Ａ」（全角の Ａ、倍角・ボールド）の 4 つの向き
    static const uint32_t ROT[4] = {0u, TATTR_ROT90, TATTR_ROT180,
                                    TATTR_ROT270};
    for (unsigned k = 0; (k < 4u); (k++)) {
        const unsigned n = text_render_char(0xFF21u, (BJOB_TITLE_ATTR | ROT[k]),
                                            B->title[k], BJOB_TITLE_CELLS);
        B->title_n = (uint8_t)n;
        c0task_yield();
    }
    __dmb();
    B->title_ready = 1u;
    B->sim_frame = vga_frame_count;
    while ((!B->stop)) {
        const uint32_t now = vga_frame_count;
        uint32_t n = ((now - B->sim_frame));
        if ((!n)) {
            c0task_sleep_us(1000u);
            continue;
        }
        if ((n > 1u))
            B->n_multi++;
        if ((n > BJ_CATCHUP)) {
            B->n_dropped += ((n - BJ_CATCHUP));
            n = BJ_CATCHUP;
        } // 大きく遅れた分は捨てる（星が飛ばないように）
        B->n_frames += n;
        B->sim_frame = now;
        for (uint32_t f = 0; (f < n); (f++))
            step_frame();
        publish();
    }
    c0task_exit_self();
}

bool bjob_start(void) {
    if (on)
        return true;
    if ((((!lr_pattern) || (lr_pattern_bytes < BANNER_OBJ_BYTES)) ||
         (!lr_palette)))
        return false;
    memcpy(lr_pattern, banner_obj_pattern, BANNER_OBJ_BYTES);
    // 色: 8 本とも淡いパステル。元の絵の明るさ（陰影）を保ったまま色だけを替える（2026-11-16 ユーザー: 画面をはなやかに、すべて淡い色で）
    static const uint8_t HUE[BJOB_PALETTES][3] = {
        {28, 10, 26}, {18, 12, 31}, {10, 26, 31}, {10, 28, 12},
        {31, 14, 22}, {31, 19, 6},  {30, 28, 8},  {22, 14, 31},
    }; // 赤紫・青紫・水色・緑・ピンク・オレンジ・黄・ラベンダー（各 0..31）
    for (unsigned p = 0; ((p < lr_palettes) && (p < BJOB_PALETTES)); (p++))
        for (unsigned i = 0; ((i < BANNER_OBJ_COLORS) && (i < LR_COLORS));
             (i++)) {
            const unsigned r = banner_obj_pal[i][0], g = banner_obj_pal[i][1],
                           b = banner_obj_pal[i][2];
            const unsigned l =
                (((((r * 77u) + (g * 150u)) + (b * 29u)) >> 8)); // 明るさ 0..31
            unsigned c[3];
            for (unsigned k = 0; (k < 3u); (k++)) {
                const unsigned base =
                    (((HUE[p][k] + 31u) /
                      2u)); // 色を白へ半分寄せる（淡いパステル）
                c[k] = (((base * (20u + ((12u * l) / 31u))) /
                         32u)); // 陰影は浅く（暗い所も淡いまま）
                if ((c[k] > 31u))
                    c[k] = 31u;
            }
            lr_palette[p][i] = RGB(c[0], c[1], c[2]);
        }
    for (unsigned i = 0; (i < LR_OBJ_COUNT); (i++))
        lr_obj_set((int)i, 0, 0, 0, 0, 8, 0, 0, false, false, false);
    B_raw = pmem_alloc(sizeof(bj_shared_t), 32, VMEM_HEAP_HIGH, "banner stars");
    if ((!B_raw))
        return false;
    B = to_cached(B_raw);
    xip_cache_invalidate_range(xoff(B), lines(sizeof *B));
    memset(B, 0, sizeof *B);
    B->rnd = ((time_us_32() | 1u));
    for (unsigned i = 0; (i < BJ_MAX); (i++))
        B->job[i].obj = (uint8_t)i;
    B->job[0].fn = spawner;
    for (unsigned n = 0; (n < 20u);
         (n++)) { // 空の画面から始まらないように、画面の中に 20 個
        const int k = pick_size();
        bjob_t *s = (((k >= 0) ? free_slot() : NULL));
        if ((!s))
            break;
        s->size = KIND[k].size;
        B->live[k]++;
        star_place(s, true);
        s->fn = star_move;
        put(s, true);
    }
    applied_seq = 0;
    n_applied = 0;
    n_applied_c0 = 0;
    n_title = 0;
    last_apply_frame = 0;
    gap_max = 0;
    gap_n = 0;
    memset(gap_hist, 0, sizeof gap_hist);
    mbox = vmem_alloc((2u * sizeof B->out), 4, VMEM_PLANE_HIGH,
                      "banner oam mailbox");
    if ((!mbox)) {
        printf("[banner] no SRAM for the OAM mailbox: no stars\n");
        pmem_free(B_raw);
        B = NULL;
        B_raw = NULL;
        return false;
    }
    mbox_seq = 0;
    mbox_idx = 0;
    publish();
    on = true;
    bjob_run(); // 始めの 20 個を OAM へ
    // 回転の表（SRAM、約 14KB。xf 128 個・三角関数・倍率）はここで取っておく（アプリ時間）。初めて
    // 要るのが Core 0 の強制開始（ライン割り込みの中の lr_frame_prepare）
    // だと、割り込みの中で vmem を取ることになる。取れなければ回らずに出る
    lr_obj_xf_update();
    video_forced_start_hook = forced_hook; // 強制開始のときは Core 0 が写す
    c0 = c0task_create(c0_main, NULL, NULL, B->stack, BJ_STACK, "banner");
    if ((!c0))
        printf(
            "[banner] no core 0 subtask: the stars stay still and the title does not turn\n");
    return true;
}

// 郵便受けの最新を OAM へ写す。Core 1 のアプリ時間（bjob_run）と、Core 0 のライン割り込みの強制開始の直前（forced_hook）から。
// 割り込みから呼ぶので SRAM に置き、SRAM だけを触る。2 つのコアが同時に写しても、同じ値を書くだけ
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと */
static void __not_in_flash_func(apply_mbox)(bool c0_isr) {
    const bj_obj_t *const m = mbox;
    if (((!m) || (!lr_pattern)))
        return;
    const uint32_t seq = mbox_seq;
    if ((seq == applied_seq))
        return; // 写し済み
    __dmb();
    const bj_obj_t *o = ((m + ((size_t)mbox_idx * BJ_MAX)));
    for (unsigned i = 0; (i < BJ_MAX); (i++), (o++)) {
        // attr2（パレット + 回転）は 1 回で書く（監査 M5）。lr_obj_set のあと回転を書くと、もう片方の
        // コアがその間に lr_frame_prepare を走らせたとき、回転 0 のまま 1 フレーム描かれうる
        lr_obj_t *const q = (&lr_oam[i]);
        q->x = o->x;
        q->y = o->y;
        q->pattern = o->unit;
        q->attr = lr_obj_attr(o->size, o->wcode, o->pri, false, false, o->show);
        q->attr2 = lr_obj_attr2(o->pal, o->rot, 0);
    }
    __dmb();
    applied_seq = seq; // 写す間に出し直されても、次の回にまた写す
    n_applied++;
    if (c0_isr)
        n_applied_c0++;
    const uint32_t f = vga_frame_count,
                   gap = ((last_apply_frame ? (f - last_apply_frame) : 1u));
    last_apply_frame = f;
    if ((gap > gap_max))
        gap_max = gap;
    gap_hist[(
        (gap <= 1u)
            ? 0
            : ((gap == 2u) ? 1 : ((gap == 3u) ? 2 : ((gap < 8u) ? 3 : 4))))]++;
    // 時刻は µs のまま控える（割り込みの中で割らない。/1000 の係数 0x10624DD3 がフラッシュの番地に見えて SRAM の検査に掛かる）
    // 2 つのコアが同時に来ても範囲の外へ書かないよう、番号を先に取ってから確かめる（監査 M5）
    const unsigned gi = gap_n;
    if (((gap >= 3u) && (gi < 16u))) {
        gap_n = ((gi + 1u));
        gap_log[gi].ms = time_us_32();
        gap_log[gi].gap = gap;
    }
}
/** @sram @isr フレームの開始の直前（video_forced_start_hook）: Core 1 の video_start_frame か、Core 0 のライン割り込みの強制開始 */
static void __not_in_flash_func(forced_hook)(void) {
    apply_mbox((get_core_num() == 0u));
}

// アプリ時間: Core 0 が出した最後の結果を OAM へ写す（写すだけ）
void bjob_run(void) {
    if ((!on))
        return;
    apply_mbox(false);
}

const text_cell_img_t *bjob_title(unsigned rot, unsigned *n) {
    if ((((!on) || (!B)) || (!B->title_ready)))
        return NULL;
    *n = B->title_n;
    n_title++;
    return B->title[(rot & 3u)];
}

void bjob_stop(void) {
    if ((!on))
        return;
    bool alive = false;
    video_forced_start_hook = NULL; // 先に外す（下で郵便受けを返す）
    if (B)
        printf(
            "[banner] stars: %lu frames on core 0 (%lu caught up, %lu dropped), %lu applied (%lu by core 0 at forced starts); title turned %lu times from core 0\n",
            (unsigned long)B->n_frames, (unsigned long)B->n_multi,
            (unsigned long)B->n_dropped, (unsigned long)n_applied,
            (unsigned long)n_applied_c0, (unsigned long)n_title);
    printf(
        "[banner] apply gaps (frames): 1=%lu 2=%lu 3=%lu 4-7=%lu 8+=%lu max=%lu\n",
        (unsigned long)gap_hist[0], (unsigned long)gap_hist[1],
        (unsigned long)gap_hist[2], (unsigned long)gap_hist[3],
        (unsigned long)gap_hist[4], (unsigned long)gap_max);
    for (unsigned i = 0; (i < gap_n); (i++))
        printf("[banner]   gap %lu frames at %lu ms\n",
               (unsigned long)gap_log[i].gap,
               (unsigned long)(gap_log[i].ms / 1000u));
    if (c0) { // サブタスクに止まってもらう（0.5 秒まで。だめなら止める）
        B->stop = 1u;
        const uint32_t t0 = time_us_32();
        while (((!c0task_is_dead(c0)) && ((time_us_32() - t0) < 500000u))) {
            c0task_kick();
            (void)mb_sleep_us(1000);
        }
        if ((!c0task_is_dead(c0))) {
            c0task_kill(c0);
            const uint32_t t1 = time_us_32();
            while (((!c0task_is_dead(c0)) && ((time_us_32() - t1) < 500000u))) {
                c0task_kick();
                (void)mb_sleep_us(1000);
            }
        }
        if (c0task_is_dead(c0))
            c0task_destroy(c0);
        else {
            alive = true;
            printf("[banner] the core 0 subtask did not stop\n");
        } // 置き場は返さない（サブタスクが使い続けうる）
        c0 = NULL;
    }
    (void)mb_sleep_us(
        40000); // 割り込みが写している最中かもしれない: 2 フレーム待ってから
    for (unsigned i = 1; (i < BJ_MAX); (i++))
        lr_obj_set((int)i, 0, 0, 0, 0, 8, 0, 0, false, false, false);
    if ((mbox && (!alive))) {
        vmem_free(mbox);
        mbox = NULL;
    }
    if ((B_raw && (!alive))) {
        xip_cache_clean_range(xoff(B), lines(sizeof *B));
        pmem_free(B_raw);
    }
    B = NULL;
    B_raw = NULL;
    on = false;
}
