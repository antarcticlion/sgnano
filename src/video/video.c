// フレームの進め方（第5段階 S2）。詳細は video.h と SPEC_lowres_2core.md §3 を参照。

#include "video/video.h"

#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include "hardware/clocks.h"
#include "video/render.h"
#include "video/vga_internal.h"
#include "video/timing.h"
#include "video/text.h"
#include "video/lowres.h"

volatile uint32_t video_start_seq = 1;

volatile uint32_t video_late_start, video_late_render;
volatile uint32_t
    video_carried_start; // 期限に描画が終わらず、ライン 0 を越えてから開始した回数（2026-10-09）
volatile uint32_t
    video_skipped_frames; // 開始のとき、表示し終えたフレームを飛ばした数（2026-10-09）
volatile uint32_t
    video_late_frame_starts; // 表示中のフレームの分の開始（遅れた開始）の数
volatile uint32_t video_late_snap[3];
// 最後の late_render のときの表示の絶対ライン・共有の次のペア・まだ描き終わっていないいちばん前のライン
static uint32_t
    vtotal_cached; // 1 フレームのライン数（video_reset で。割り込みから使う）
volatile uint32_t video_done_line_min = 0xFFFFFFFFu, video_done_line_max,
                  video_start_line_max;
volatile uint32_t video_wait_timeout;
volatile uint32_t video_refresh_max_us;
volatile uint32_t video_refresh_cells;

// 開始の期限（表示ライン）。
// 【重要】描画が次フレームのペア0に着手できるのは表示ライン498から（先行28ラインの条件
// (pair_abs+1)-d <= 28 を解くと L >= 498）。core1 のペア1は500から。
// 期限を500に置くと、強制開始の瞬間に両コアが同時に着手できてしまい、PSRAM の取得が
// 一気に走って表示用 DMA が1ライン分の先行を失う（= 画面が壊れる）。
// 498より前に置けば、強制開始でも通常どおり 498(core0) -> 500(core1) とずれて始まる。
// 【T3・2026-09-27】既定値は**タイミング記述子**から来る（`app_deadline_line`）。
// ここの配列はモードごとに手で動かして確かめるための上書き（`D` キー）。
// `video_reset()` が記述子の値で埋め直す。
uint16_t video_start_deadline_line[VGA_MODE_COUNT] = {488, 488, 488, 488};

static volatile bool
    start_issued; // このフレームの「開始」が出た（表示ライン0 で落とす）
static volatile bool
    past_deadline; // 期限を過ぎたが、そのとき描画が終わっていなかった
static volatile bool done_seen; // 今の描画区間の「描画終了」を記録済み
static volatile bool
    carried; // past_deadline をライン 0 を越えて持ち越した（その開始は表示中のフレームの分）
// 【2026-10-17】期限で強制開始したあと、アプリ（core1）がまだアプリ時間の仕事をしている（自分の開始を出していない）。
// その間アプリはフラッシュのコードを走らせていることがあるので、描画は取得の間アプリのコアを待たせる（render.c）。以前はアプリと描画の
// 片方が同じ core0 にいて、描画の IRQ がアプリを止めていたので、重なりが半分で済んでいた
volatile bool video_app_overrun;
// 開始を出すかどうかの判断の排他（2026-10-17）。ライン割り込みは core0、アプリの開始は core1 なので、割り込みの禁止では排他にならない
static spin_lock_t *vs_lock;

// 描画終了か（= 今のフレームのペアがすべて描き終わったか。render_frame_done）
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static inline bool __not_in_flash_func(render_done)(void) {
    return render_frame_done((video_start_seq - 1));
}

/** @sram @core1 SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */

bool __not_in_flash_func(video_render_active)(void) {
    return (!render_done());
}

uint32_t video_frame_count(void) {
    return vga_frame_count;
}

// 「開始」を出す。core0 のライン割り込みか、割り込みを止めたスレッドモードからのみ呼ぶこと
// （video_start_seq の読み書きを1コア・排他にするため）。
/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */
static inline void __not_in_flash_func(issue_start)(uint32_t line) {
    start_issued = true;
    past_deadline = false;
    done_seen = false;
    __dmb(); // 表示資源の書き換えを終えてから描画を始めさせる
    video_start_seq++;
    // 【2026-10-09】描画が次に始めるフレームの先頭（共有の次のペアの絶対ライン）が、もう表示し終えたフレームなら、その分だけ
    // 開始の番号を進めて丸ごと飛ばさせる。描画が 2 フレーム以上止まると、開始が 1 回しか出ないまま 2 フレーム進み、描画は
    // 「いま表示しているフレーム」より前を描こうとして、毎フレーム全ペアを「間に合わない」として飛ばすだけになった
    // （開始は 1 フレームに 1 回なので自分では追いつけず、pair_max=0 のまま毎ライン underrun）。test_frame.py の (7)
    if (vtotal_cached) {
        uint32_t a = render_next_abs;
        const uint32_t frame0 =
            ((vga_abs_line -
              vga_line_index)); // いま表示しているフレームのライン 0
        for (unsigned k = 0;
             ((k < 8u) && ((int32_t)((a + vtotal_cached) - frame0) <= 0));
             (k++)) {
            a += vtotal_cached;
            video_start_seq++;
            video_skipped_frames++;
        }
        // 表示中のフレームの分（遅れた開始。途中から描く）なら、このフレームの開始の枠を使わない: 同じフレームの窓で
        // 次のフレームの開始も出す。【2026-10-09】描画の止まりが次のフレームの期限を越えて終わると、持ち越した開始が
        // 表示中のフレームの分になり、次のフレームの開始が出る機会が無いまま 1 フレーム遅れに固定された
        // （毎フレーム、窓での開始が表示中のフレームの末尾の数ラインを描くだけ。test_frame.py の (9)）
        if (((int32_t)(a - frame0) <= 0)) {
            start_issued = false;
            video_late_frame_starts++;
        }
    }
    if ((line > video_start_line_max))
        video_start_line_max = line;
    render_kick(); // 両コアをすぐ起こす（次のライン割り込みを待たない）
}

/** @sram @isr SRAM に置く。フラッシュ上の関数を呼ばないこと（objdump で飛び先を確認する） */

void (*volatile video_forced_start_hook)(void);
// 強制開始の直前（Core 0 のライン割り込みの中）: 登録した仕事（OAM を写す）をして、OAM の要約を作り直す（2026-11-27）
static inline void __not_in_flash_func(forced_start_prepare)(void) {
    void (*const f)(void) = video_forced_start_hook;
    if (f) {
        f();
        lr_frame_prepare();
    }
}

static void __not_in_flash_func(line_tick_locked)(uint32_t line);
void __not_in_flash_func(video_line_tick)(uint32_t line) {
    if ((!vs_lock))
        return; // video_reset の前
    spin_lock_unsafe_blocking(
        vs_lock); // ライン割り込みの中（割り込みは止まっている）
    line_tick_locked(line);
    spin_unlock_unsafe(vs_lock);
}
static void __not_in_flash_func(line_tick_locked)(uint32_t line) {
    // ライン 0: 前のフレームで開始が出ていなければ past_deadline を残す（描画が終わり次第、このフレームの途中でも開始する）。
    // 【2026-10-09】ここで下ろしていたため、期限に描画が終わらず（late_render）ライン 0 を過ぎてから終わると、そのフレームの開始が
    // 一度も出なかった。以後、描画は「いま表示しているフレーム」を描こうとして全ペアを飛ばす、1 フレーム遅れのまま固定され、
    // 毎ライン underrun（毎秒 2.8 万）が表示経路を作り直すまで続いた（exFAT・NTFS の PNG を受け場 2 つで速く読んだとき）
    // 持ち越して出す開始は「いま表示しているフレーム」の分（途中から描く）なので、出したあとも start_issued を下ろしたままにして、
    // このフレームの窓で次のフレームの開始も出す（立てると次の開始が出ず、また 1 フレーム遅れに戻る。test_frame.py の (6)）
    if ((line == 0)) {
        if (start_issued)
            past_deadline = false;
        else if (past_deadline)
            carried = true;
        start_issued = false;
    }

    const bool done = render_done();
    if ((done && (!done_seen))) { // 描画終了の時点の表示ラインを記録する
        done_seen = true;
        if ((line < video_done_line_min))
            video_done_line_min = line;
        if ((line > video_done_line_max))
            video_done_line_max = line;
    }
    if (start_issued)
        return;

    if ((line == video_start_deadline_line[vga_get_mode()])) {
        if (done) {
            forced_start_prepare();
            issue_start(
                line); // 描画は終わっているのにアプリが開始を出していない -> 強制開始
            video_late_start++;
            video_app_overrun = true; // アプリはまだアプリ時間の仕事の中
        } else {
            video_late_render++; // 描画がまだ終わっていない -> 強制開始はしない
            // どこまで描けているか（2026-10-09、描画が 2 フレーム以上止まる件の手がかり）: 表示ライン・共有の次のペア・描き終わっていないいちばん前
            video_late_snap[0] = vga_abs_line;
            video_late_snap[1] = render_next_abs;
            video_late_snap[2] = render_earliest_abs();
            past_deadline = true;
        }
    } else if ((past_deadline && done)) {
        forced_start_prepare();
        issue_start(line); // 期限を過ぎたあと、描画が終わった時点で開始する
        if (carried) {
            carried = false;
            start_issued = false;
            video_carried_start++;
        }
    }
}

static void (*idle_hook)(void);
void video_set_idle_hook(void (*fn)(void)) {
    idle_hook = fn;
}

static uint32_t
    frame_us_cached; // 1フレームの長さ（µs）。recompute_tick が埋める

// 表示ラインがアプリ時間の窓（描画が終わりうる所 = 表示ライン数 - ring_lead から、開始の期限まで）にあるか
static bool in_app_window(void) {
    const vga_timing_t *t = vga_timing_current();
    const uint32_t line = vga_line_index;
    const uint32_t lo = ((vga_timing_v_active(t) - t->ring_lead)),
                   hi = video_start_deadline_line[vga_get_mode()];
    return (((line >= lo) && (line < hi)));
}

void video_wait_render_done(void) {
    // 上限は3フレーム分。超えたら諦めて戻る（アプリを止めないため）。
    // 【2026-10-05】2 フレームだった。開始がライン 0 より後に出ると、次の窓まで約 1.85 フレームかかり、ぎりぎりで諦めていた
    const uint64_t limit =
        ((time_us_64() + (3u * (frame_us_cached ? frame_us_cached : 16700u))));
    // 【2026-10-05】描画が終わっていても、表示ラインがアプリ時間の窓に入るまで待つ。アプリが長い仕事（PNG の解読）で
    // 開始を出さないうちにアプリ時間が次のフレームのライン 0 を越えると、その開始は次のフレームのものと数えられ、
    // 期限の強制開始が起きない。すると「描画は終わった」ままになり、ここが表示期間の途中で戻って、アプリ時間の
    // 仕事（PSRAM への書き込み）が表示と取り合った（ライン 52 で 7 行に 13.7ms、underrun 約 15,000・表示経路の作り直し 47 回）
    while ((video_render_active() || (!in_app_window()))) {
        if ((time_us_64() > limit)) {
            video_wait_timeout++;
            return;
        }
        if (idle_hook)
            idle_hook(); // USB ホストなど、待っている間に進めたい処理
        tight_loop_contents();
    }
}

// グリフの展開を止めるか: 描画が始まった・アプリ時間の残りがわずか（2026-10-05、上限を全セルにしたので）
uint32_t video_app_us_left(void);
static bool refresh_stop(void) {
    return ((video_render_active() || (video_app_us_left() < 120u)));
}

void video_start_frame(void) {
    // 【2026-11-27】開始の直前の仕事（起動バナーの星を OAM へ）。開始を出す道（アプリのループ・app_yield・ファイラーのタスク）は
    // すべてここを通る。強制開始がもう出ていたら（アプリが遅れた）描画が始まっているので触らない（強制開始の側で済ませている）
    {
        void (*const f)(void) = video_forced_start_hook;
        if ((f && (!start_issued)))
            f();
    }
    lr_frame_prepare(); // ローレゾの OAM の要約（アプリ時間に書き換えた OAM をこのフレームの描画へ。2026-10-31）
    // グリフ展開はフォント ROM（フラッシュ）を読むので、描画が始まったら中断する
    const uint32_t t0 = time_us_32();
    video_refresh_cells =
        text_refresh_until(TEXT_REFRESH_MAX_CELLS, refresh_stop);
    const uint32_t us = ((time_us_32() - t0));
    if ((us > video_refresh_max_us))
        video_refresh_max_us = us;

    // 期限による強制開始（core0 のライン割り込み）と重ならないよう、確認と発行を排他にする（2026-10-17 からスピンロック）。
    // 区間は数命令だけなのでライン割り込みへの影響はない。
    const uint32_t save = spin_lock_blocking(vs_lock);
    if ((!start_issued))
        issue_start(vga_line_index);
    video_app_overrun = false;
    spin_unlock(vs_lock, save);
}

// ---- フレームの tick（T4）----
//
// 【重要・2026-09-27 実測】**毎フレーム計算してはいけない。**
// 64bit の除算（`__aeabi_uldivmod`）が入るため、デモが毎フレーム呼んだだけで
// `pair_max` が 55/58µs -> 58/61µs に悪化した（core0 のアプリ処理が描画と
// SRAM を奪い合うため。lrdemo の変更だけを戻して切り分け済み）。
// これらの値は**タイミングが変わるときしか変化しない**ので、
// `video_reset()`（= 表示経路を作り直すとき）で1回だけ計算して持っておく。
static uint32_t
    frame_q16_per_us; // 1µs あたりの進み（16.16）。掛け算だけで使える

static void recompute_tick(void) {
    const vga_timing_t *t = vga_timing_current();
    vtotal_cached = vga_timing_v_total(t);
    const uint64_t clks =
        (((uint64_t)vga_timing_line_clks(t) * vga_timing_v_total(t)));
    frame_us_cached = (uint32_t)((clks * 1000000u) / clock_get_hz(clk_sys));
    // per_sec * frame_us / 1e6 を掛け算だけで出すための係数
    frame_q16_per_us = (uint32_t)(((uint64_t)frame_us_cached << 16) / 1000000u);
}

uint32_t video_frame_period_us(void) {
    return frame_us_cached;
}

uint32_t video_frame_hz_q16(void) {
    return ((frame_us_cached
                 ? (uint32_t)(((uint64_t)1000000u << 16) / frame_us_cached)
                 : 0));
}

uint32_t video_per_second_q16(uint32_t per_sec) {
    return ((per_sec * frame_q16_per_us)); // 掛け算1回。除算は起きない
}

void video_reset(void) {
    if ((!vs_lock))
        vs_lock = spin_lock_init(spin_lock_claim_unused(true));
    recompute_tick(); // フレームの tick を1回だけ計算する（T4）
    // 期限をタイミング記述子から埋め直す（T3）。`D` キーでの上書きもここで戻る
    const uint16_t dl = vga_timing_current()->app_deadline_line;
    for (unsigned m = 0; (m < VGA_MODE_COUNT); (m++))
        video_start_deadline_line[m] = dl;

    video_start_seq = 1;
    start_issued = false;
    past_deadline = false;
    done_seen = false;
    carried = false;
    video_app_overrun = false;
}

void video_print_state(void) {
    printf(
        "[vid] start_seq=%u next_f=%u busy_f=%d/%d active=%d issued=%d past_deadline=%d deadline=%u\n",
        (unsigned)video_start_seq, (unsigned)render_next_f,
        (int)(int32_t)render_busy_f[0], (int)(int32_t)render_busy_f[1],
        (int)video_render_active(), (int)start_issued, (int)past_deadline,
        (unsigned)video_start_deadline_line[vga_get_mode()]);
}

// アプリ時間の残り（強制開始の期限のラインまで、µs）。期限を過ぎていれば 0（2026-10-05）。
// アプリ時間にフラッシュのコードで重い仕事をするとき、残りを見て次のフレームへ回すために使う
uint32_t video_app_us_left(void) {
    const vga_timing_t *t = vga_timing_current();
    if ((!t))
        return 0;
    const uint32_t line = vga_line_index,
                   dl = video_start_deadline_line[vga_get_mode()];
    const uint32_t vt = vga_timing_v_total(t);
    // アプリ時間は描画が先に終わった表示期間の終わり（31kHz でライン 453 あたり）から期限まで。期限の手前の
    // 1/4 フレームより前（描画がまだ終わっていないはずの所）は 0 とする
    if ((((!vt) || (line >= dl)) || ((dl - line) > (vt / 4u))))
        return 0;
    return (uint32_t)(((uint64_t)(dl - line) * video_frame_period_us()) / vt);
}
