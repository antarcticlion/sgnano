// Ruby のプログラムを走らせる（2026-10-11、SPEC_mruby.md）。フラッシュ。
// - ファイル（.rb / .mrb）は PSRAM へ読み込む。ヒープ（VM とコンパイラ）・記号の表・C のスタックも PSRAM（ユーザー判断）
// - 【2026-10-23】実行は Ruby のタスク（M33BEATOS の優先度 9、アプリ 8 より低い。スタックは PSRAM の 32KB）。rb_work はメモリを用意して
//   タスクを作るだけで戻り、アプリのループはそのまま回る（アプリが描画の終わりを待って眠る間に Ruby が走る）。終わったら（タスクが
//   MB_T_DEAD になったら）次の rb_work が後片づけをする。以前はアプリのタスクの中でスタックを切り替えて走らせ、10ms ごとに app_yield で
//   ループを 1 周回していた。待つ所（ファイル・vsync・キー・画面の頼み）は眠って待つ
// - 画面はモード1（テキストのみ、FB を表示しない）。だからアプリ時間の外でもフラッシュのコードを走らせ、PSRAM に書いてよい
//   （CLAUDE.md の決まり）。FB を表示するモードで走らせるなら、ここを設計し直す
// - ESC で止める（区切りの口から longjmp で抜け、mrbc_cleanup で消す）
#include "gfx/gfx_sys.h"
#include "m33beatos.h"
#include "mb_port.h"
#include "core0/c0task.h"
#include "audio/sndmgr.h"
#include "audio/sndseq.h"
#include "audio/music/music.h"
#include "rbrun.h"
#include "rbcore.h"
#include "rbterm.h"
#if !SGNANO_RUBY_MRUBY
#include "rbfile.h"
#endif
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#if !SGNANO_RUBY_MRUBY
#include "mrubyc.h"
#endif
#include "filer/filer.h"
#include "python/pyrun.h" // py_active（終わりの保険で、ほかの言語が走っていないか見る。2026-11-27）
#include "filer/fstr.h" // L(): 時間の表示を表示の言語で（2026-11-21）
#include "filer/fview.h"
#include "gpio/userio.h"
#include "input/keycode.h"
#include "mem/vmem.h"
#include "app/app.h"
#include "video/text.h"
#include "video/vga.h"
#include "video/video.h"
#include "video/render.h"
#include "video/lowres.h"
#include "video/lowres_m7.h"
#include "video/bitmap8.h"
#include "video/screen.h"
#include "rbmach.h"
#include "app/rtc.h"
#include "input/usbkbd.h"
#include "input/usbtablet.h"
#include "input/usbmouse.h"
#include "input/usbpad.h"
#include "input/usbmsc.h"
#include "mod/dynload.h"
#include "video/timing.h"
#include "fs/fstime.h"
#include "pico/stdlib.h"
#include "hardware/xip_cache.h"
#include "psram/psram.h"
#include "sgnano_heap.h"
#include "sgx/sgx.h"
#include "sgx/sgcalc_image.h"
#include "sgx/tracker_image.h"
#include "sgx/comrun_image.h"
#include "sgx_api.h"
#include "rbpath.h"
#include "rbfs.h"
#include "rbchild.h"
#include "app/strclip.h" // 切れてよい snprintf（2026-11-28、-Wformat-truncation）

#define RB_SRC_MAX (1024u * 1024u) // 読み込むファイルの上限
#define RB_HEAP_INIT_BYTES                                                     \
    SGNANO_HEAP_MIN // 最初の 64KB（足りなければ rbcore が 64KB ずつ増やす）
#define RB_STACK_BYTES                                                         \
    (32u *                                                                     \
     1024u) // C のスタック（構文解析・コード生成の再帰。defines.txt の PRISM_DEPTH_MAXIMUM と合わせる）
#define RB_TASK_PRIO                                                           \
    20u // Ruby のタスクの優先度（アプリ 16・音楽 17・先読み 18 より低い。2026-11-24）
#define STATUS_ROW 29u
#define C_STATUS (TATTR(15, 1))

enum {
    RB_IDLE,
    RB_LOADING,
    RB_READY,
    RB_RUNNING,
    RB_WRITING,
    RB_DONE,
    RB_CLOSED
};

// 走らせる間だけ PSRAM に取るもの（jmp_buf も SRAM に置かない）
typedef struct {
    jmp_buf jb;
    uint8_t *heap;
    void *symtab;
    uint8_t *stack;
} run_mem_t;

#define RB_KEYS                                                                \
    256u // 届いて取られていないキーの数の上限（2 のべき乗、長行入力対応 2026-11-26）
#define RB_LINE 250u // 標準入力の 1 行のバイト数の上限
typedef struct {
    uint8_t state;
    bool stop_req, close_req, status_dirty, is_mrb;
    screen_mode_t prev_mode, mode;
    const vga_timing_t *prev_timing;
    bool
        fb_was_visible; // 画面モードを変えないとき（M）: FB を隠して、戻ったら元へ
    char name[64];      // ファイルの名前
    char prog
        [40]; // 外部実行ファイルの見出しの名前（"Doom" など。無ければ ""、2026-10-25）
    char status[192]; // 時間（日本語）も入る（2026-10-25）
    char cwd
        [264]; // 始めのフォルダ（Dir.pwd、"A:/dir"。ファイラーのいまのフォルダ）
    uint8_t *src; // ファイルの中身（PSRAM、終わりに 0 を足す）
    uint32_t src_len;
    run_mem_t *m;
    // コンパイルだけして書き出す（ファイラーの M、2026-10-11）
    bool compile_only, check_only, write_started;
    volatile bool write_done, write_ok;
    char out_path[300];
    rb_writer_t writer;
    uint8_t *out; // 書き出すバイトコード（PSRAM。ヒープは返すので写しておく）
    uint32_t out_len, out_pos;
    uint8_t disp0, write0; // 実行前の FB のページ（終わったら戻す）
    // Machine（2026-10-11）: 画面の操作はアプリ時間に頼んで、終わるまで待つ
    volatile uint8_t rq_kind; // RQ_*（0 = 無し）
    // アプリのタスクが頼みを受け取って片付けている途中（2026-12-13）。頼んだ側は
    // これが立っていれば 2 秒であきらめない
    volatile bool rq_taken;
    int rq_arg;
    const char *rq_result;
    // キー入力（2026-10-16）: ファイラーから届いたキー（ESC のほか）の環。Machine.key と標準入力の行の入力が取る
    uint16_t keys[RB_KEYS];
    volatile uint16_t key_head,
        key_tail; // 入れた数・取った数（環の添字は & (RB_KEYS - 1u)）
    char in[RB_LINE +
            2]; // 標準入力: 打ち終えた行（"\n" で終わる）と、読んだ位置
    uint16_t in_len, in_pos;
    // REPL（2026-10-30）: 続きの行を溜める（1 行 250 バイトまでなので、4 行ぶん）
    bool repl;
    volatile bool
        ime_line; // 行の入力で IME が組み立て中（ESC を止める頼みにせず IME へ渡す。2026-11-15）
    char repl_line[1024];
    uint16_t repl_len;
    // 画面モード 3（2026-10-17）: CLUT8 のパレットの写し（読み返し用）と、ローレゾのオブジェクト・スクロール・表示の影
    uint16_t fbpal[256];
    rbm_lr_obj_t lr_oam[RBM_LR_OBJS];
    rbm_lr_ctrl_t lr_ctrl;
    struct {
        bool bg[2];
        uint16_t sx[2], sy[2];
    } lr_ext; // BG2・BG3 の影（2026-11-29、α3。BG0・BG1 は lr_ctrl。SGX の sgx_lr_ctrl_t と同じ形を保つため別に持つ）
    volatile bool lr_dirty; // 影を次のアプリ時間に写す
    bool lr_opened; // Ruby がローレゾ面を開いた（終わったら閉じて SRAM を返す）
    bool bm8_opened; // Ruby がビットマップ面（モード 7）を開いた（2026-10-23）
    bool
        src_on_sys; // 走らせたファイルが S:（内蔵フラッシュ）にある（2026-10-28）
    // 外部実行ファイル（SGX、2026-10-24、src/sgx/）
    bool is_sgx;
    bool is_com; // .com/.68K/.X/.OS9（内蔵 comrun。2026-12-15）
    bool popup; // ファイラーの画面を残して上の窓で（2026-11-16）
    bool
        is_shell; // シェル sgsh（2026-11-01）: ファームに組み込んだ sgsh（段取りは SGX と同じ）
    bool
        is_shell_script; // .CSH を sgsh で走らせる（ファイルのスクリプトを source して抜ける。2026-12-17）
    bool
        is_basic; // SG BASIC の .bas / .sgb（2026-10-31）: ファームに組み込んだ sgbasic へ渡す（段取りは SGX と同じ）
    bool is_sgcalc; // ファームに埋め込んだ SGCALC の像を走らせる（2026-11-04）
    bool
        is_tracker; // ファームに埋め込んだ SGNO TRACKER の像を走らせる（2026-11-04）
    bool
        show_term; // 終わったあと端末を見せる（画面をモード 1 へ。アプリ時間に）
    uint32_t sgx_flags;
    int exit_code;
    bool
        exec_exit; // Kernel#exec で終わる（終了番号をそのままシェルへ返す。2026-11-03）
    char sgx_path[200];
    char sgx_args
        [4]
        [200]; // パスを渡すので 200（ほかのパスの置き場とそろえる。100 で Ys II の 102 バイトのパスが切れた、2026-11-08）
    int sgx_argc;
    bool
        sgx_file; // .sgx をファイルから直に読む（R.src を持たない。2026-11-06、ABI 4.0 の実装: 1MB の上限と二重取りをやめた）
} rb_state_t;
_Static_assert((sizeof(rbm_lr_obj_t) == sizeof(lr_obj_t)),
               "rbm_lr_obj_t must match lr_obj_t");
_Static_assert((((RBM_LR_OBJS == LR_OBJ_COUNT) &&
                 (RBM_LR_COLORS == LR_COLORS)) &&
                (RBM_LR_MAP_W == LR_MAP_W)),
               "lowres sizes");
_Static_assert(((((((RBM_LR_ME_TILE == LR_ME_TILE) &&
                    (RBM_LR_ME_PAL_SHIFT == LR_ME_PAL_SHIFT)) &&
                   (RBM_LR_ME_HFLIP == LR_ME_HFLIP)) &&
                  (RBM_LR_ME_VFLIP == LR_ME_VFLIP)) &&
                 (RBM_LR_ME_PALS == LR_ME_PALS)) &&
                (RBM_LR_OBJ_SHOW == LR_OBJ_SHOW)),
               "lowres bits");
enum {
    RQ_NONE,
    RQ_MODE,
    RQ_FB_VISIBLE,
    RQ_TEXT_VISIBLE,
    RQ_DISP_PAGE,
    RQ_WRITE_PAGE,
    RQ_FB_RELEASE,
    RQ_FB_ACQUIRE
};
// 実行の状態は PSRAM に置く（SRAM を食わないため。約 0.7KB）。初めて開くときに取って返さない。
// 読むのはアプリ時間（ファイラーから）と Ruby の実行の中（モード1 / FB を隠している）だけ
static rb_state_t *RS;
#define R (*RS)
#define RB_LOWRES_RESERVE                                                      \
    (24u *                                                                     \
     1024u) // USB のファイル読み書き（受け場 16KB + 2KB、名前 4KB）のために残す空き（2026-10-28）
#define RB_LOWRES_TEXT_KEEP                                                    \
    (20u *                                                                     \
     1024u) // テキスト面のグリフの行（1 行 1,280 B）を 15 行ほど出せる空き（2026-11-13。16KB = 12 行ではテスト用アプリの下の行が欠けた）
static mb_task_t
    rb_tcb; // Ruby のタスク（2026-10-23。実行のたびに作り、終わると MB_T_DEAD）
static bool rb_task_live; // 作って、まだ後片づけしていない
static uint32_t rb_t0;
// 時間の表示（2026-10-25 ユーザー指示）: .rb はコンパイルの時間と実行の時間、.mrb・.sgx は実行の時間（メモリに読み込み終えて走り始めてから終わるまで）。
// ミリ秒に四捨五入して秒で（0.000 になれば「0.001 秒未満」）。終わりの状態の行に出し、.sgx がそのままファイラーへ戻るときはファイラーの 29 行目へ
static uint32_t rb_compile_us, rb_run_us;
static bool rb_compiled, rb_ran; // 測れた（コンパイルした・走り始めた）
static uint32_t rb_run_t0;
static char rb_timing
    [128]; // 最後の時間の文（日本語の決まった形。遠隔の RSTAT が返す: rb_last_timing）
static char rb_timing_disp
    [128]; // 同じ時間を表示の言語で（状態の行・ファイラーの 29 行目。2026-11-21）
static char rb_timing_note[192]; // 名前つき（ファイラーの 29 行目へ）
static bool
    rb_note_pending; // .sgx がそのままファイラーへ戻った: ファイラーが 29 行目に出す
// loc = 表示の言語に訳す（L()）。訳さないときは RSTAT の決まった形（日本語）。数は言語によらず 1.234 の形
static void sec_str(uint32_t us, char *out, unsigned n, bool loc) {
    const uint32_t ms = (((us + 500u) / 1000u));
    if ((!ms)) {
        snprintf(out, n, "%s", (loc ? L("0.001 秒未満") : "0.001 秒未満"));
        return;
    }
    char num[16];
    snprintf(num, sizeof num, "%lu.%03lu", (unsigned long)(ms / 1000u),
             (unsigned long)(ms % 1000u));
    snprintf(out, n, (loc ? L("%s 秒") : "%s 秒"), num);
}
static void timing_text(char *out, unsigned n, bool compiled, uint32_t cus,
                        bool ran, uint32_t rus, bool loc) {
    char a[48], b[48];
    out[0] = 0;
    if (compiled)
        sec_str(cus, a, sizeof a, loc);
    if (ran)
        sec_str(rus, b, sizeof b, loc);
    if ((compiled && ran))
        snprintf(out, n,
                 (loc ? L("コンパイル %s  実行 %s") : "コンパイル %s  実行 %s"),
                 a, b);
    else if (compiled)
        snprintf(out, n, (loc ? L("コンパイル %s") : "コンパイル %s"), a);
    else if (ran)
        snprintf(out, n, (loc ? L("実行 %s") : "実行 %s"), b);
}
static void make_timing(void) {
    timing_text(rb_timing, sizeof rb_timing, rb_compiled, rb_compile_us, rb_ran,
                rb_run_us, false);
    timing_text(rb_timing_disp, sizeof rb_timing_disp, rb_compiled,
                rb_compile_us, rb_ran, rb_run_us, true);
}
const char *rb_last_timing(void) {
    return rb_timing;
}
// MicroPython の終わり（2026-11-01、2026-11-21 に表示の言語も）: RSTAT の決まった形と表示の文を同じ所に作り、表示の文を返す
const char *rb_set_timing(bool compiled, uint32_t compile_us, bool ran,
                          uint32_t run_us) {
    rb_compiled = compiled;
    rb_compile_us = compile_us;
    rb_ran = ran;
    rb_run_us = run_us;
    make_timing();
    return rb_timing_disp;
}
bool rb_take_timing_note(char *out, unsigned n) {
    if ((!rb_note_pending))
        return false;
    rb_note_pending = false;
    snprintf(out, n, "%s", rb_timing_note);
    return true;
}
static void rb_finish(void);
static void sgx_start_task(void);
static bool rb_is_basic_name(const char *n);
static bool
    sgx_live; // 外部実行ファイルが走っている（下の rb_work で使う。2026-10-24）
static bool
    sgx_dynhold_active; // SGX のために常駐モジュールをフラッシュへ下ろしている（2026-11-30）
static bool
    sgx_dynhold_saved; // その前の hold の値（手動の DYN HOLD を戻すため）

// SGX の像・ヒープを SRAM に取る前に、常駐モジュール（pad/ufi/iso）をフラッシュへ下ろす
// （別の SGX アプリの申し送り、2026-11-30。DYN HOLD と同じ状態を作る）。hold はアプリ時間の
// dynload_poll（100ms ごと）で効き、下ろした SRAM は 200ms 後に返る。rb_work が全部下りるまで待つ。
// 使い手を数え、最後の使い手が終わったら元の hold へ戻す（2026-12-05。いまの使い手は SGX だけ。
// Ruby・Python でも下ろす形を試したが、計算が約 16% 遅くなったので戻した。docs/notes/audio.md）
static unsigned dynhold_users;
void rb_dynhold_begin(const char *who) {
    const uint32_t irq = save_and_disable_interrupts();
    const bool first = (((dynhold_users++) == 0u));
    if (first) {
        sgx_dynhold_saved = dynload_hold_get();
        dynload_hold(true);
        sgx_dynhold_active = true;
    }
    restore_interrupts(irq);
    if (first)
        printf("[dyn] %s: moving the resident modules (pad/ufi/iso) to flash first\n",
               who);
}
void rb_dynhold_end(void) {
    const uint32_t irq = save_and_disable_interrupts();
    if ((dynhold_users && ((--dynhold_users) == 0u))) {
        dynload_hold(sgx_dynhold_saved);
        sgx_dynhold_active = false;
    }
    restore_interrupts(irq);
}
static bool sgx_hold_mine; // SGX の分を数えている（begin を 2 度数えない）
static void sgx_dynhold_begin(void) {
    if (sgx_hold_mine)
        return;
    sgx_hold_mine = true;
    rb_dynhold_begin("SGX");
}
static void sgx_dynhold_end(void) {
    if ((!sgx_hold_mine))
        return;
    sgx_hold_mine = false;
    rb_dynhold_end();
}
static volatile bool
    shell_child_busy; // シェルが子の言語を走らせている（キーをシェルが横取りしない）
static volatile bool
    shell_child_stop; // その子を止める頼み（Ctrl-C・Shift+ESC。シェルの R.stop_req は使わない）
static volatile bool
    shell_child_susp; // その子を一時停止する頼み（Ctrl-Z。2026-11-24）
static volatile int rb_fg_child =
    -1; // 現在フォアグラウンドで実行中の Ruby 子スロット ID (-1 = なし)

// ---- シェル / マクロの子 Ruby（独立スロット、最大 RB_CHILD_MAX 本同時実行。2026-11-24）----
#define RB_CHILD_MAX 4u
#define RB_CHILD_PRIO                                                          \
    22u // シェル（prio 20）より低い（start /s 直後に即サスペンド可）
#define RB_CHILD_SLICE_US 10000u // 子どうしのタイムスライス（µs）

static void *cached(void *p) {
    return (void *)(((uintptr_t)p - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE);
}
static uintptr_t xip_off(const void *cached_p) {
    return (((uintptr_t)cached_p - XIP_BASE));
}
static uint32_t round_line(uint32_t n) {
    return ((((n + XIP_CACHE_LINE_SIZE) - 1u) &
             (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
}

typedef struct rb_child_slot rb_child_slot_t;
typedef struct {
    rb_child_slot_t *slot;
    jmp_buf jb;
    uint8_t *heap_u, *symtab_u, *stack_u, *src_u;
    uint32_t src_len;
    bool is_mrb, repl, compile_only, check_only, exec_exit;
    bool has_sink, term_shared, term_opened;
    volatile bool tick_started, cleaned;
    int pio2_owner, gfx_owner; // 走り始めたときの持ち主の番号（止められたときに返す。監査 M2-15）
    rbterm_sink_t sink;
    char name[64], cwd[264];
    char argv[4][100];
    int argc;
    char in[RB_LINE + 2];
    uint16_t in_len, in_pos;
    char repl_line[1024];
    uint16_t repl_len;
    uint8_t *out;
    uint32_t out_len;
    char out_path[300];
} rb_child_inst_t;

struct rb_child_slot {
    mb_task_t tcb;
    rb_child_inst_t *inst; // PSRAM cached
    void *inst_u;          // PSRAM uncached
    volatile bool reserved;
    volatile bool active;
    volatile bool done;
    volatile bool stop_req;
    volatile bool suspended;
    volatile bool
        keep; // rb_child_release(id) までスロットと終了コード・mrbc 出力を保持
    int exit_code;
    uint8_t *out_buf; // mrbc 出力（タスク終了後に inst から退避）
    uint32_t out_len;
    char *out_path; // PSRAM（mrbc 時のみ確保）
};

static rb_child_slot_t rb_children[RB_CHILD_MAX];

static rb_child_slot_t *rb_child_by_id(int id) {
    if (((id < 0) || (id >= (int)RB_CHILD_MAX)))
        return NULL;
    return (&rb_children[id]);
}
static rb_child_slot_t *rb_cur_child(void) {
    const mb_task_t *self = mb_self();
    if ((!self))
        return NULL;
    for (unsigned i = 0; (i < RB_CHILD_MAX); (i++)) {
        if ((rb_children[i].inst && ((&rb_children[i].tcb) == self)))
            return (&rb_children[i]);
    }
    return NULL;
}
int rb_vm_slot(void) {
    const mb_task_t *self = mb_self();
    if ((!self))
        return 0;
    for (unsigned i = 0; (i < RB_CHILD_MAX); (i++)) {
        if ((rb_children[i].inst && ((&rb_children[i].tcb) == self)))
            return (int)(1u + i);
    }
    return 0;
}
static void rb_children_reap(void);
static bool rb_any_child_active(void) {
    for (unsigned i = 0; (i < RB_CHILD_MAX); (i++)) {
        const rb_child_slot_t *s = (&rb_children[i]);
        if ((!s->active))
            continue;
        if (((s->done || s->stop_req) && (s->tcb.state == MB_T_DEAD)))
            continue;
        return true;
    }
    return false;
}

bool rb_child_active(int id) {
    rb_children_reap();
    const rb_child_slot_t *s = rb_child_by_id(id);
    return ((s && s->active));
}
int rb_child_code(int id) {
    const rb_child_slot_t *s = rb_child_by_id(id);
    return ((s ? s->exit_code : 0));
}
bool rb_child_suspend(int id) {
    rb_child_slot_t *s = rb_child_by_id(id);
    if (((((!s) || (!s->active)) || s->done) || (s->tcb.state == MB_T_DEAD)))
        return false;
    if ((mb_kill((&s->tcb), MB_SIGSTOP) != MB_OK))
        return false;
    s->suspended = true;
    return true;
}
bool rb_child_resume(int id) {
    rb_child_slot_t *s = rb_child_by_id(id);
    if (((((!s) || (!s->active)) || s->done) || (s->tcb.state == MB_T_DEAD)))
        return false;
    s->suspended = false;
    return ((mb_kill((&s->tcb), MB_SIGCONT) == MB_OK));
}
bool rb_child_suspended(int id) {
    const rb_child_slot_t *s = rb_child_by_id(id);
    return (((s && s->active) && s->suspended));
}
void rb_child_stop(int id) {
    rb_child_slot_t *s = rb_child_by_id(id);
    if (((!s) || (!s->active)))
        return;
    s->stop_req = true;
    if (s->suspended)
        (void)rb_child_resume(id);
}
void rb_child_force_stop(int id) {
    rb_child_slot_t *s = rb_child_by_id(id);
    if ((((!s) || (!s->active)) || (s->tcb.state == MB_T_DEAD)))
        return;
    s->stop_req = true;
    s->suspended = false;
    (void)mb_kill((&s->tcb), MB_SIGKILL);
}
bool rb_child_take_output(int id, const char **path, uint8_t **buf,
                          uint32_t *len) {
    rb_child_slot_t *s = rb_child_by_id(id);
    if (((!s) || (!s->out_buf)))
        return false;
    if (path)
        *path = ((s->out_path ? s->out_path : ""));
    if (buf)
        *buf = s->out_buf;
    if (len)
        *len = s->out_len;
    return true;
}
void rb_child_output_done(int id) {
    rb_child_slot_t *s = rb_child_by_id(id);
    if ((!s))
        return;
    if (s->out_buf) {
        pmem_free(s->out_buf);
        s->out_buf = NULL;
    }
    if (s->out_path) {
        pmem_free(s->out_path);
        s->out_path = NULL;
    }
    s->out_len = 0;
}
void rb_child_release(int id) {
    rb_children_reap();
    rb_child_slot_t *s = rb_child_by_id(id);
    if ((!s))
        return;
    rb_child_output_done(id);
    s->keep = false;
}
// シェルが子を走らせている間（2026-11-02、段 3）: キーは子のもの。Ctrl-C / Shift+ESC は shell_child_stop に、Ctrl-Z は shell_child_susp に。
// シェルは sh_intr / sh_susp で取る。R.stop_req は使わない（シェル自身の強制停止と混ざるため）
void rb_shell_child_busy(bool on) {
    shell_child_busy = on;
    if (on) {
        shell_child_stop = false;
        shell_child_susp = false;
    }
}
bool rb_take_shell_child_stop(void) {
    const bool b = shell_child_stop;
    shell_child_stop = false;
    return b;
}
bool rb_take_shell_child_susp(void) {
    const bool b = shell_child_susp;
    shell_child_susp = false;
    return b;
}
void rb_shell_post_stop(void) {
    shell_child_stop = true;
}
void rb_shell_post_susp(void) {
    shell_child_susp = true;
}
void rb_child_set_fg(int id) {
    rb_fg_child = id;
}
bool rb_shell_running(void) {
    return (((RS && (R.state != RB_IDLE)) && R.is_shell));
}
bool rb_shell_child_fg(void) {
    return shell_child_busy;
}
void rb_child_reset_stop(void) {
    if (RS)
        R.stop_req = false;
}

static void set_status(const char *s) {
    snprintf(R.status, sizeof R.status, "%s", s);
    R.status_dirty = true;
}

bool rb_active(void) {
    return (((RS && (R.state != RB_IDLE)) || rb_any_child_active()));
}

static void free_src(void) {
    if (R.src) {
        pmem_free(R.src);
        R.src = NULL;
    }
}

// 実行の状態 RS を取る（初めての 1 回だけ。返さない）。Machine の下回り（rbm_*）は
// R を使うので、Ruby・シェル・SGX のほか Python を始めるときも呼ぶ（2026-12-13。
// 起動して初めて走らせたのが Python だと RS が NULL のままで、fb_palette などが
// 番地 0 の近く（ブート ROM）を読み書きしていた）
bool rb_state_ensure(void) {
    if (RS)
        return true;
    rb_state_t *s = pmem_alloc(sizeof *s, 8, VMEM_HEAP_HIGH, "ruby state");
    if ((!s))
        return false;
    memset(s, 0, sizeof *s);
    RS = s;
    return true;
}

static bool rb_open_ex(const char *path, const char *name, uint32_t size,
                       const rb_run_opts_t *opts, const char **why,
                       bool image) {
    if ((!rb_state_ensure())) {
        *why = "no PSRAM";
        return false;
    }
    if ((R.state != RB_IDLE)) {
        *why = "already running";
        return false;
    }
    if ((!rbterm_open())) {
        *why = "no PSRAM for the terminal";
        return false;
    }
    const char *dot = ((name ? strrchr(name, '.') : NULL));
    const bool sgx_file = (((((((!image) && dot) && ((dot[1] | 0x20) == 's')) &&
                              ((dot[2] | 0x20) == 'g')) &&
                             ((dot[3] | 0x20) == 'x')) &&
                            (!dot[4])));
    const bool com_ext =
        (dot && (((((dot[1] | 0x20) == 'c') && ((dot[2] | 0x20) == 'o')) &&
                  ((dot[3] | 0x20) == 'm') && (!dot[4])) ||
                 (((dot[1] | 0x20) == '6') && ((dot[2] | 0x20) == '8') &&
                  ((dot[3] | 0x20) == 'k') && (!dot[4])) ||
                 (((dot[1] | 0x20) == 'x') && (!dot[2])) ||
                 (((dot[1] | 0x20) == 'o') && ((dot[2] | 0x20) == 's') &&
                  (dot[3] == '9') && (!dot[4]))));
    const bool com_file = ((!image) && com_ext);
    if ((image || sgx_file || com_file)) {
        R.src = NULL;
        R.src_len = 0;
    } else {
        if ((!size)) {
            rbterm_close();
            *why = "the file is empty";
            return false;
        }
        if ((size > RB_SRC_MAX)) {
            rbterm_close();
            *why = "the file is too large (1 MB at most)";
            return false;
        }
        R.src = pmem_alloc((size + 1u), 4, VMEM_PLANE, "ruby source");
        if ((!R.src)) {
            rbterm_close();
            *why = "no PSRAM for the file";
            return false;
        }
        if ((!fload_open(path, size, why))) {
            rbterm_close();
            free_src();
            return false;
        }
        R.src_len = 0;
    }
    snprintf(R.name, sizeof R.name, "%s", name);
    filer_cwd(R.cwd, sizeof R.cwd);
    if (image)
        R.src_on_sys = false;
    else {
        const char drive = rb_path_drive(path);
        R.src_on_sys = ((
            (drive ? drive : rb_path_drive(R.cwd)) ==
            'S')); // S: のファイル読み出しは USBFAT の受け場を取らない（2026-10-28）
    }
    R.mode = ((opts ? opts->mode : SCREEN_TEXT));
    R.lr_opened = false;
    R.lr_dirty = false;
    R.bm8_opened = false;
    screen_lowres_allow_small = false;
    screen_lowres_planes = 0;
    R.compile_only = (((opts && opts->mrb_out) && opts->writer));
    R.check_only = false;
    if (R.compile_only) {
        snprintf(R.out_path, sizeof R.out_path, "%s", opts->mrb_out);
        R.writer = opts->writer;
    }
    R.out = NULL;
    R.out_len = ((R.out_pos = 0));
    R.write_started = ((R.write_done = ((R.write_ok = false))));
    R.prev_mode = screen_get_mode();
    R.prev_timing = vga_timing_current();
    R.disp0 = (uint8_t)app_fb_disp();
    R.write0 = (uint8_t)app_fb_write();
    R.fb_was_visible = vga_fb_visible();
    // ファイラーの上の窓で（2026-11-16、コンテキストメニューの !）: 画面モードも字もそのまま。いまの画面を端末の写しに取り込み、
    // プログラムはその上に窓を描く（progress_box）。一覧の置き場は返す（描き直すのは戻ってから）
    R.popup = (((opts && opts->popup) && (image || sgx_file || com_file)));
    filer_release_sram(); // 一覧（約 35KB）と下書き（約 14KB）を返す（ローレゾ・ビットマップ面のため。2026-11-03）
    if (R.popup) {
        rbterm_capture();
        R.mode = R.prev_mode;
        vga_set_fb_visible(
            false); // FB の取得を止める（取得の間 core1 を待たせない。戻ったら元へ）
    } else {
        if ((R.mode != R.prev_mode)) {
            const char *e = screen_set_mode(R.mode);
            if (e)
                printf("[ruby] screen mode %u: %s\n", (unsigned)R.mode, e);
        }
        vga_set_fb_visible(
            false); // 始めは FB を表示しない（モード2 にしたら Machine が表示する。表示の間は core0 を待たせて取得と重ねない）
        text_enable(true);
        text_clear(TATTR_CLEAR);
    }
    R.stop_req = ((R.close_req = false));
    R.rq_taken = false;
    R.rq_kind = RQ_NONE;
    R.key_head = ((R.key_tail = 0));
    R.in_len = ((R.in_pos = 0));
    R.is_sgx = ((image || sgx_file || com_file));
    R.is_com = com_file;
    R.is_basic = false;
    R.is_shell = false;
    R.is_shell_script = false;
    R.is_sgcalc = image;
    R.is_tracker = false;
    R.exit_code = 0;
    R.show_term = false;
    R.prog[0] = 0;
    R.sgx_file = sgx_file;
    R.repl = false;
    R.repl_len = 0;
    if (image)
        snprintf(R.sgx_path, sizeof R.sgx_path, "%s", name);
    else { // 外部実行ファイルのパス（絶対。ファイラーはドライブの中のパスを渡すので、いまのフォルダとファイルの名前から）
        if ((!rb_path_resolve(R.cwd, name, R.sgx_path, sizeof R.sgx_path)))
            snprintf(R.sgx_path, sizeof R.sgx_path, "%s",
                     name); // "../DOOM.SGX" も
        (void)path;
    }
    R.sgx_argc = 0;
    for (int i = 0; ((opts && (i < opts->argc)) && (i < 4)); (i++)) {
        snprintf(R.sgx_args[i], sizeof R.sgx_args[i], "%s", opts->argv[i]);
        R.sgx_argc++;
    }
    char s[96];
    if ((image || sgx_file || com_file)) { // .sgx / .com は sgx_start_task が走らせる
        R.state = RB_READY;
        rb_want_run = true;
        snprintf(s, sizeof s, " %s  running", R.name);
    } else {
        R.state = RB_LOADING;
        snprintf(s, sizeof s, " %s  loading...", R.name);
    }
    set_status(s);
    return true;
}

bool rb_popup(void) {
    return (((RS && (R.state != RB_IDLE)) && R.popup));
}
bool rb_open(const char *path, const char *name, uint32_t size,
             const rb_run_opts_t *opts, const char **why) {
    return rb_open_ex(path, name, size, opts, why, false);
}

// ファームに埋め込んだ SGCALC を開く（2026-11-04）。file は .ods/.fods/.csv の絶対パス（NULL なら新規）。
bool rb_open_sgcalc(const char *file, const char **why) {
    rb_run_opts_t o = {.mode = SCREEN_TEXT};
    if ((file && (*file))) {
        o.argv[0] = file;
        o.argc = 1;
    }
    return rb_open_ex("SGCALC", "SGCALC", 0, (&o), why, true);
}

// ファームに埋め込んだ SGNO TRACKER を開く（2026-11-04）。file は .SGT / .SMF の絶対パス（NULL なら空の画面）。
bool rb_open_tracker(const char *file, const char **why) {
    rb_run_opts_t o = {.mode = SCREEN_TEXT};
    if ((file && (*file))) {
        o.argv[0] = file;
        o.argc = 1;
    }
    const bool ok = rb_open_ex("TRACKER", "SGNO TRACKER", 0, (&o), why, true);
    if (ok) {
        R.is_sgcalc = false;
        R.is_tracker = true;
    }
    return ok;
}

// REPL を始める（2026-10-30）。ファイルを読まず、ファイラーのいまのフォルダで VM を開いたまま 1 行ずつ走らせる。
// 画面はモード 1（テキストのみ）。終わりは Ctrl-D か ESC。false = 開けない（why に理由）
bool rb_open_repl(const rb_run_opts_t *opts, const char **why) {
    if ((!rb_state_ensure())) {
        *why = "no PSRAM";
        return false;
    }
    if ((R.state != RB_IDLE)) {
        *why = "already running";
        return false;
    }
    if ((!rbterm_open())) {
        *why = "no PSRAM for the terminal";
        return false;
    }
    R.src = NULL;
    R.src_len = 0;
    R.is_mrb = false;
    R.is_sgx = false;
    R.is_com = false;
    R.sgx_file = false;
    R.is_shell = false;
    R.is_shell_script = false;
    R.is_sgcalc = false;
    R.is_tracker = false;
    R.repl = true;
    R.repl_len = 0;
    R.popup = false;
    R.compile_only = false;
    R.check_only = false;
    R.out = NULL;
    R.out_len = ((R.out_pos = 0));
    R.write_started = ((R.write_done = ((R.write_ok = false))));
    snprintf(R.name, sizeof R.name, "REPL");
    filer_cwd(R.cwd, sizeof R.cwd);
    R.src_on_sys = false;
    R.mode = ((opts ? opts->mode : SCREEN_TEXT));
    R.lr_opened = false;
    R.lr_dirty = false;
    R.bm8_opened = false;
    screen_lowres_allow_small = false;
    screen_lowres_planes = 0;
    R.prev_mode = screen_get_mode();
    R.prev_timing = vga_timing_current();
    R.disp0 = (uint8_t)app_fb_disp();
    R.write0 = (uint8_t)app_fb_write();
    R.fb_was_visible = vga_fb_visible();
    filer_release_sram(); // 一覧（約 35KB）と下書き（約 14KB）を返す（ローレゾ・ビットマップ面のため。2026-11-03）
    if ((R.mode != R.prev_mode)) {
        const char *e = screen_set_mode(R.mode);
        if (e)
            printf("[ruby] screen mode %u: %s\n", (unsigned)R.mode, e);
    }
    vga_set_fb_visible(false);
    text_enable(true);
    text_clear(TATTR_CLEAR);
    R.stop_req = ((R.close_req = false));
    R.rq_taken = false;
    R.rq_kind = RQ_NONE;
    R.key_head = ((R.key_tail = 0));
    R.in_len = ((R.in_pos = 0));
    R.exit_code = 0;
    R.show_term = false;
    R.prog[0] = 0;
    R.sgx_argc = 0;
    R.state = RB_READY; // 読み込むものが無い: すぐ rb_work が走らせる
    rb_want_run = true;
    set_status(" REPL  (Ctrl-D or ESC: quit)");
    return true;
}

// シェル sgsh（2026-11-01、src/shell/）: ファイルを読まず、ファームに組み込んだ sgsh を SGX のプログラムと同じ段取りで走らせる。
// script_abs が NULL なら対話シェル、あればその .CSH を source して抜ける（2026-12-17）。
static bool rb_open_shell_ex(const char *script_abs, const char *script_name,
                             const char **why) {
    const rb_run_opts_t *opts = NULL;
    if ((!rb_state_ensure())) {
        *why = "no PSRAM";
        return false;
    }
    if ((R.state != RB_IDLE)) {
        *why = "already running";
        return false;
    }
    if ((!rbterm_open())) {
        *why = "no PSRAM for the terminal";
        return false;
    }
    R.src = NULL;
    R.src_len = 0;
    R.is_mrb = false;
    R.is_sgx = true;
    R.is_com = false;
    R.sgx_file = false;
    R.is_shell = true;
    R.is_shell_script = (script_abs != NULL);
    R.is_sgcalc = false;
    R.is_tracker = false;
    R.is_basic = false;
    R.repl = false;
    R.repl_len = 0;
    R.popup = false;
    R.compile_only = false;
    R.check_only = false;
    R.out = NULL;
    R.out_len = ((R.out_pos = 0));
    R.write_started = ((R.write_done = ((R.write_ok = false))));
    if (script_abs) {
        snprintf(R.name, sizeof R.name, "%s",
                 ((script_name && script_name[0]) ? script_name : "sgsh"));
        snprintf(R.sgx_path, sizeof R.sgx_path, "%s", script_abs);
        rb_path_parent(script_abs, R.cwd, sizeof R.cwd);
    } else {
        snprintf(R.name, sizeof R.name, "sgsh");
        filer_cwd(R.cwd, sizeof R.cwd);
        snprintf_clip(
            R.sgx_path, sizeof R.sgx_path, "%s/sgsh",
            R.cwd); // 親のフォルダ = いまのフォルダ（シェルの始めのフォルダ）
    }
    R.src_on_sys = false;
    R.mode = ((opts ? opts->mode : SCREEN_TEXT));
    R.lr_opened = false;
    R.lr_dirty = false;
    R.bm8_opened = false;
    screen_lowres_allow_small = false;
    screen_lowres_planes = 0;
    R.prev_mode = screen_get_mode();
    R.prev_timing = vga_timing_current();
    R.disp0 = (uint8_t)app_fb_disp();
    R.write0 = (uint8_t)app_fb_write();
    R.fb_was_visible = vga_fb_visible();
    filer_release_sram(); // 一覧（約 35KB）と下書き（約 14KB）を返す（ローレゾ・ビットマップ面のため。2026-11-03）
    if ((R.mode != R.prev_mode)) {
        const char *e = screen_set_mode(R.mode);
        if (e)
            printf("[ruby] screen mode %u: %s\n", (unsigned)R.mode, e);
    }
    vga_set_fb_visible(false);
    // シェル切り替え時にモード 2 フレームバッファを解放して PSRAM 空きを増やす（2026-11-24）
    (void)app_fb_free();
    text_enable(true);
    text_clear(TATTR_CLEAR);
    R.stop_req = ((R.close_req = false));
    R.rq_taken = false;
    R.rq_kind = RQ_NONE;
    R.key_head = ((R.key_tail = 0));
    R.in_len = ((R.in_pos = 0));
    R.exit_code = 0;
    R.show_term = false;
    R.prog[0] = 0;
    R.sgx_argc = 0;
    R.state = RB_READY; // 読み込むものが無い: すぐ rb_work が走らせる
    rb_want_run = true;
    set_status(script_abs ? " sgsh script  running"
                          : " sgsh  (exit or Ctrl-D: back to the filer, "
                            "Shift+ESC: stop)");
    return true;
}

bool rb_open_shell(const char **why) {
    return rb_open_shell_ex(NULL, NULL, why);
}

bool rb_open_shell_script(const char *abs, const char *name,
                          const char **why) {
    if (((!abs) || (!abs[0]))) {
        *why = "bad script path";
        return false;
    }
    return rb_open_shell_ex(abs, name, why);
}

// シェル sgsh の子（2026-11-02、PLAN_shell_lang.md 段 2）。シェルの R を丸ごと退避し、
// 子の R で普通の .rb / .mrb を走らせる。終わりは rb_finish がシェルの R を戻す。
// キーの環の未読のものを取り出す・足す（2026-11-06）。シェルの R と子の R を入れ替える・戻すときに、未読のキーを引き継ぐのに使う
static bool child_sink_line(rb_child_inst_t *c) {
    c->in_len = ((c->in_pos = 0));
    for (;;) {
        unsigned char ch;
        if ((rbterm_sink_read((&ch), 1) <= 0))
            return ((c->in_len != 0));
        if ((ch == '\r'))
            continue;
        if ((c->in_len < RB_LINE))
            c->in[(c->in_len++)] = (char)ch;
        if ((ch == '\n'))
            return true;
    }
}

static void rb_child_run_repl(rb_child_inst_t *c) {
    char err[160];
    rbterm_puts(
        "\nmruby 4.0 REPL -- Ruby を 1 行ずつ。Ctrl-D か ESC で終わり\n");
    for (;;) {
        rbterm_puts((c->repl_len ? ".. " : ">> "));
        if ((!child_sink_line(c)))
            break;
        unsigned n = c->in_len;
        if ((n && (c->in[(n - 1u)] == '\n')))
            n--;
        if ((!n)) {
            c->repl_len = 0;
            continue;
        }
        if (((((unsigned)c->repl_len + n) + 1u) >= sizeof c->repl_line)) {
            rbterm_puts_err("line too long\n");
            c->repl_len = 0;
            continue;
        }
        memcpy((c->repl_line + c->repl_len), c->in, n);
        c->repl_len = (uint16_t)(c->repl_len + n);
        c->repl_line[(c->repl_len++)] = '\n';
        bool more = false;
        if (rb_repl_eval(c->repl_line, c->repl_len, (&more), err, sizeof err)) {
            c->repl_len = 0;
        } else if (more) {
            // 続きの行を待つ
        } else {
            rbterm_puts_err("SyntaxError: ");
            rbterm_puts_err(err);
            rbterm_puts_err("\n");
            c->repl_len = 0;
        }
    }
    rbterm_puts("\n");
}

static void rb_child_task(void *arg) {
    rb_child_slot_t *s = arg;
    rb_child_inst_t *c = s->inst;
    if (s->stop_req) {
        c->cleaned = true;
        s->done = true;
        return;
    }
    if (c->has_sink)
        rbterm_bind_task(mb_self(), c->sink.out, c->sink.in, c->sink.user);
    c->pio2_owner = userio_current_owner();
    c->gfx_owner = gfx_sys_current_owner();
    c->exec_exit = false;
    char err[160];
    const int why = setjmp(c->jb);
    if ((!why)) {
        rb_tick_start();
        c->tick_started = true;
        rb_core_init(cached(c->heap_u), RB_HEAP_INIT_BYTES,
                     cached(c->symtab_u));
#if SGNANO_RUBY_MRUBY
        {
            const char *av[4] = {NULL, NULL, NULL, NULL};
            for (int i = 0; ((i < c->argc) && (i < 4)); (i++))
                av[i] = c->argv[i];
            rb_core_set_argv(c->argc, av);
        }
#endif
        if ((((!c->compile_only) && (!c->check_only)) &&
             (!rb_core_files_init(c->cwd, err, sizeof err)))) {
            rbterm_puts_err("could not set up File/Dir: ");
            rbterm_puts_err(err);
            rbterm_puts_err("\n");
            s->exit_code = 1;
            goto out;
        }
        if (c->repl) {
            rb_child_run_repl(c);
            goto out;
        }
        if ((c->check_only && c->is_mrb)) {
            rbterm_puts("Syntax OK\n");
            goto out;
        }
        const uint8_t *src = cached(c->src_u);
        const uint8_t *mrb = src;
        if ((!c->is_mrb)) {
            uint32_t ml = 0;
            rb_tick_feed_set((unsigned)(1 + (s - rb_children)), true);
            mrb = rb_compile((const char *)src, c->src_len, (&ml), err,
                             sizeof err);
            rb_tick_feed_set((unsigned)(1 + (s - rb_children)), false);
            if ((!mrb)) {
                rbterm_puts_err("SyntaxError: ");
                rbterm_puts_err(err);
                rbterm_puts_err("\n");
                s->exit_code = 1;
                goto out;
            }
            if (c->check_only) {
                rbterm_puts("Syntax OK\n");
                goto out;
            }
            if (c->compile_only) {
                c->out = pmem_alloc(ml, 4, VMEM_PLANE, "ruby mrb out");
                if ((!c->out)) {
                    rbterm_puts_err("no PSRAM for the bytecode\n");
                    s->exit_code = 1;
                    goto out;
                }
                memcpy(c->out, mrb, ml);
                c->out_len = ml;
                goto out;
            }
        }
        if ((!rb_load(mrb, err, sizeof err))) {
            rbterm_puts_err(err);
            rbterm_puts_err("\n");
            s->exit_code = 1;
            goto out;
        }
#if SGNANO_RUBY_MRUBY
        if (((!rb_vm_run()) && (!s->exit_code)))
            s->exit_code = 1;
#else
        mrbc_run();
#endif
    } else if ((why == 3)) {
        // Kernel#exec: 終了番号は rb_mrb_exit_with_status が入れてある
    } else {
        s->exit_code = 1;
        rbterm_puts(((why == 1) ? "\n[stopped]\n" : "\n[aborted]\n"));
    }
out:
    userio_pio2_release(userio_current_owner());
    userio_mculink_release(userio_current_owner());
    gfx_sys_release_owner(gfx_sys_current_owner());
#if SGNANO_RUBY_MRUBY
    {
        uint32_t total = 0, used = 0, fr = 0, frags = 0;
        rb_heap_stat((&total), (&used), (&fr), (&frags));
        if (rb_core_heap_corrupt())
            rb_core_abandon();
        else
            rb_core_cleanup();
    }
#endif
    c->cleaned = true;
    if (c->tick_started) {
        c->tick_started = false;
        rb_tick_stop();
    }
    if ((c->compile_only && c->out)) {
        s->out_buf = c->out;
        s->out_len = c->out_len;
        s->out_path =
            pmem_alloc(sizeof c->out_path, 4, VMEM_HEAP_HIGH, "ruby mrb path");
        if (s->out_path)
            snprintf(s->out_path, sizeof c->out_path, "%s", c->out_path);
        c->out = NULL;
        c->out_len = 0;
    }
    if (((!c->exec_exit) && s->exit_code))
        s->exit_code = 1;
    s->done = true;
    rbterm_unbind_task(mb_self());
}

void rb_tick_irq_reset(int slot);
static void rb_child_free_slot(unsigned idx) {
    rb_child_slot_t *s = (&rb_children[idx]);
    rb_child_inst_t *c = s->inst;
    if ((!c))
        return;
    rb_tick_irq_reset((int)(1u + idx)); // その VM の tick を止めた区間の残りを捨てる（監査 M2-11）
    if ((!c->cleaned)) {
        // 片づけを通らずに消えた（SIGKILL）: 持っていた PIO2 と描画の画像を返す（監査 M2-15）
        userio_pio2_release(c->pio2_owner);
        userio_mculink_release(c->pio2_owner);
        gfx_sys_release_owner(c->gfx_owner);
#if SGNANO_RUBY_MRUBY
        rb_core_abandon_slot((int)(1u + idx));
#endif
        c->cleaned = true;
        if (c->tick_started) {
            c->tick_started = false;
            rb_tick_stop();
        }
    }
    if (c->term_shared)
        rbterm_unbind_task((&s->tcb));
    else if (c->term_opened)
        rbterm_close();
    c->term_shared = false;
    c->term_opened = false;
    if (c->out) {
        pmem_free(c->out);
        c->out = NULL;
    }
    if (c->src_u) {
        xip_cache_invalidate_range(
            (xip_off(cached(c->src_u)) &
             (~(uintptr_t)(XIP_CACHE_LINE_SIZE - 1u))),
            round_line(((c->src_len + 1u) + XIP_CACHE_LINE_SIZE)));
        pmem_free(c->src_u);
        c->src_u = NULL;
    }
    if (c->stack_u) {
        xip_cache_invalidate_range(xip_off(cached(c->stack_u)), RB_STACK_BYTES);
        pmem_free(c->stack_u);
        c->stack_u = NULL;
    }
    if (c->symtab_u) {
        xip_cache_invalidate_range(xip_off(cached(c->symtab_u)),
                                   round_line(rb_core_symtab_bytes()));
        pmem_free(c->symtab_u);
        c->symtab_u = NULL;
    }
    if (c->heap_u) {
        xip_cache_invalidate_range(xip_off(cached(c->heap_u)),
                                   RB_HEAP_INIT_BYTES);
        pmem_free(c->heap_u);
        c->heap_u = NULL;
    }
    void *inst_u = s->inst_u;
    s->inst = NULL;
    s->inst_u = NULL;
    s->suspended = false;
    xip_cache_invalidate_range(
        (xip_off(c) & (~(uintptr_t)(XIP_CACHE_LINE_SIZE - 1u))),
        round_line((sizeof *c + XIP_CACHE_LINE_SIZE)));
    if (inst_u)
        pmem_free(inst_u);
}

// 【2026-12-05、監査・低】いくつものタスクから呼ばれるので、1 度に 1 つだけが入る
// （同じ枠を 2 度返さない。取れなければ飛ばす: 呼び手は繰り返し呼ぶ。SGX の reap と同じ形）
static volatile bool rb_reap_busy;
static void rb_children_reap(void) {
    const uint32_t irq = save_and_disable_interrupts();
    const bool mine = (!rb_reap_busy);
    if (mine)
        rb_reap_busy = true;
    restore_interrupts(irq);
    if ((!mine))
        return;
    for (unsigned i = 0; (i < RB_CHILD_MAX); (i++)) {
        rb_child_slot_t *s = (&rb_children[i]);
        if ((!s->active))
            continue;
        if (((s->done || s->stop_req) && (s->tcb.state == MB_T_DEAD))) {
            rb_child_free_slot(i);
            s->active = false;
        }
    }
    rb_reap_busy = false;
}

static int rb_child_reserve_slot(void) {
    const bool held = vmem_lock_take();
    int pick = -1;
    for (unsigned i = 0; (i < RB_CHILD_MAX); (i++)) {
        if ((((!rb_children[i].reserved) && (!rb_children[i].active)) &&
             (!rb_children[i].keep))) {
            rb_children[i].reserved = true;
            pick = (int)i;
            break;
        }
    }
    vmem_lock_give(held);
    return pick;
}

int rb_child_open_ex(const rb_child_opts_t *o, const char **why) {
    rb_children_reap();
    const int id = rb_child_reserve_slot();
    if ((id < 0)) {
        *why = "too many Ruby instances (max 4)";
        return -1;
    }
    rb_child_slot_t *s = (&rb_children[id]);
    void *inst_u = pmem_alloc(sizeof(rb_child_inst_t), 8, VMEM_HEAP_HIGH,
                              "ruby child inst");
    if ((!inst_u)) {
        s->reserved = false;
        *why = "no PSRAM for Ruby";
        return -1;
    }
    rb_child_inst_t *c = cached(inst_u);
    xip_cache_invalidate_range(
        (xip_off(c) & (~(uintptr_t)(XIP_CACHE_LINE_SIZE - 1u))),
        round_line((sizeof *c + XIP_CACHE_LINE_SIZE)));
    memset(c, 0, sizeof *c);
    c->pio2_owner = ((c->gfx_owner = -1)); // 走り始めるまで持ち主なし
    c->slot = s;
    s->inst = c;
    s->inst_u = inst_u;
    s->keep = true;
    s->done = false;
    s->stop_req = false;
    s->suspended = false;
    s->exit_code = 0;
    s->out_buf = NULL;
    s->out_len = 0;
    s->out_path = NULL;

    const char *path = o->path;
    const char *name = o->name;
    const char *cwd = o->cwd;
    uint32_t size = o->size;
    if (o->sink) {
        c->sink = (*o->sink);
        c->has_sink = true;
    }
    c->repl = o->repl;
    c->compile_only = o->compile_only;
    c->check_only = o->check_only;
    if ((o->out_path && (*o->out_path)))
        snprintf(c->out_path, sizeof c->out_path, "%s", o->out_path);
    snprintf(c->name, sizeof c->name, "%s",
             ((name && (*name)) ? name : ((path && (*path)) ? path : "ruby")));
    if ((cwd && (*cwd)))
        snprintf(c->cwd, sizeof c->cwd, "%s", cwd);
    else
        filer_cwd(c->cwd, sizeof c->cwd);
    c->argc = 0;
    for (int i = 0; ((o->argv && (i < o->argc)) && (i < 4)); (i++)) {
        snprintf(c->argv[i], sizeof c->argv[i], "%s",
                 (o->argv[i] ? o->argv[i] : ""));
        c->argc++;
    }

    if (o->repl) {
        c->src_u = NULL;
        c->src_len = 0;
    } else if (o->text) {
        size = o->text_len;
        if (((!size) || (size > RB_SRC_MAX))) {
            *why = "the source is empty or too large (1 MB at most)";
            goto fail;
        }
        c->src_u = pmem_alloc((size + 1u), 4, VMEM_PLANE, "ruby child source");
        if ((!c->src_u)) {
            *why = "no PSRAM for the source";
            goto fail;
        }
        memcpy(c->src_u, o->text, size);
        c->src_u[size] = 0;
        c->src_len = size;
    } else if (path) {
        if (((!size) || (size > RB_SRC_MAX))) {
            *why = "the file is empty or too large (1 MB at most)";
            goto fail;
        }
        c->src_u = pmem_alloc((size + 1u), 4, VMEM_PLANE, "ruby child source");
        if ((!c->src_u)) {
            *why = "no PSRAM for the file";
            goto fail;
        }
        uint32_t got = 0;
        const rbfs_err_t e = rbfs_read(path, c->src_u, size, (&got));
        if (e) {
            *why = rbfs_strerror(e);
            goto fail;
        }
        c->src_u[got] = 0;
        c->src_len = got;
    } else {
        *why = "no source";
        goto fail;
    }
    c->is_mrb = ((c->src_u && rb_is_mrb(c->src_u, c->src_len)));
    c->term_shared = rbterm_is_open();
    if ((!c->term_shared)) {
        if ((!rbterm_open())) {
            *why = "no PSRAM for the terminal";
            goto fail;
        }
        c->term_opened = true;
    }
    render_park_on = true;
    c->heap_u = pmem_alloc(RB_HEAP_INIT_BYTES, 8, VMEM_HEAP_LOW, "ruby heap");
    if ((!c->heap_u))
        c->heap_u =
            pmem_alloc(RB_HEAP_INIT_BYTES, 8, VMEM_HEAP_HIGH, "ruby heap");
    c->symtab_u =
        pmem_alloc(rb_core_symtab_bytes(), 8, VMEM_HEAP_HIGH, "ruby symbols");
    c->stack_u = pmem_alloc(RB_STACK_BYTES, 8, VMEM_HEAP_HIGH, "ruby stack");
    if ((((!c->heap_u) || (!c->symtab_u)) || (!c->stack_u))) {
        *why = "no PSRAM for Ruby";
        goto fail;
    }
    xip_cache_invalidate_range(xip_off(cached(c->heap_u)), RB_HEAP_INIT_BYTES);
    xip_cache_invalidate_range(xip_off(cached(c->symtab_u)),
                               round_line(rb_core_symtab_bytes()));
    if (c->src_u) {
        xip_cache_invalidate_range(
            (xip_off(cached(c->src_u)) &
             (~(uintptr_t)(XIP_CACHE_LINE_SIZE - 1u))),
            round_line(((c->src_len + 1u) + XIP_CACHE_LINE_SIZE)));
    }
    xip_cache_invalidate_range(xip_off(cached(c->stack_u)), RB_STACK_BYTES);
    if ((mb_task_create((&s->tcb), "ruby", rb_child_task, s, cached(c->stack_u),
                        RB_STACK_BYTES, RB_CHILD_PRIO) != MB_OK)) {
        *why = "could not start the Ruby task";
        goto fail;
    }
    // 同じ優先度（22）の子どうしで時間を分け合う（2026-12-13。背景で CPU を
    // 使い切る子がいると、後から起こした子が一度も走れなかった）
    mb_task_set_slice_us((&s->tcb), RB_CHILD_SLICE_US);
    s->active = true;
    s->reserved = false;
    return id;

fail:
    c->cleaned = true;
    rb_child_free_slot((unsigned)id);
    s->keep = false;
    s->reserved = false;
    return -1;
}

static void load_chunk(const uint8_t *p, uint32_t n, uint32_t off, void *user) {
    (void)user;
    if (((off + n) > fload_size()))
        n = (((fload_size() > off) ? (fload_size() - off) : 0u));
    memcpy((R.src + off), p, n);
    if (((off + n) > R.src_len))
        R.src_len = ((off + n));
}

// 閉じる。画面モードを戻して表示経路を作り直したら、そのフレームはほかに何もしない（RB_CLOSED で 1 フレーム持つ）。
// 【2026-10-11、積み残し 35】FB の形式が変わる（モード 1 -> 2）ので、作り直しの中でテストパターンを FB に描いていた
// （600KB、アプリ時間が 86ms に延びた。ファイラーの FB の中身も消えた）。続けて同じフレームでファイラーの全体を描き直すと、
// 次のフレームの描画が間に合わず underrun が約 400、表示経路の自動の作り直しが走った。起動時のバナーの終わりと同じ作法にする
static void close_now(void) {
    if (R.out) {
        pmem_free(R.out);
        R.out = NULL;
    }
    vga_raster_clear(); // the program's per-line backdrop/CLUT/scroll goes back to defaults
    rbterm_close();
    free_src();
    // 外部実行ファイルがモード 7 でテキスト面を閉じていると、先にモードを戻そうとしても
    // テキスト面を確保できず、ビットマップ面（65KB）も残る。先にビットマップ面を返す（2026-10-30）
    if ((R.is_sgx && bm8_is_open())) {
        bm8_enable(false);
        const char *e = bm8_close();
        if (e)
            printf("[ruby] bitmap: %s\n", e);
    }
    if ((R.prev_timing && (vga_timing_current() != R.prev_timing))) {
        app_fb_keep = true;
        const char *e = screen_set_timing(R.prev_timing);
        if (e)
            printf("[ruby] timing reset: %s\n", e);
        app_fb_keep = false;
    }
    if ((screen_get_mode() != R.prev_mode)) {
        app_fb_keep = true; // テストパターンを描かない（FB の中身を残す）
        const char *e = screen_set_mode(R.prev_mode);
        if (e) {
            printf("[ruby] screen mode %u: %s (fallback to text)\n",
                   (unsigned)R.prev_mode, e);
            (void)screen_set_mode(SCREEN_TEXT);
        }
        app_fb_keep = false;
    }
    if ((R.lr_opened &&
         (!lr_ctrl
               .enable))) { // Ruby が開いたローレゾ面を閉じて SRAM を返す（2026-10-17。オブジェクトも隠しておく）
        memset(lr_oam, 0, sizeof lr_oam);
        lr_ctrl.bg_enable[0] = ((lr_ctrl.bg_enable[1] = true));
        lr_ctrl.obj_enable = true;
        lr_ctrl.sx[0] =
            ((lr_ctrl.sy[0] = ((lr_ctrl.sx[1] = ((lr_ctrl.sy[1] = 0))))));
        const char *e = lr_close();
        if (e)
            printf("[ruby] lowres plane: %s\n", e);
        R.lr_opened = false;
    }
    // 【2026-11-27】保険: ほかに走っているプログラムが無いのに、表示していないローレゾ面が残っていたら閉じる。どこかで「開いた印」が
    // 立たずに残った面を、次のプログラムが引き継いで誰も閉じないまま SRAM を抱え続け、ファイラーが「一覧のためのメモリが足りません」に
    // なった（mode6_15k.sgx の件）。ファイラーの画面（モード 2）はローレゾ面を使わない
    if ((((lr_is_open() && (!lr_ctrl.enable)) && (!rb_any_child_active())) &&
         (!py_active()))) {
        printf(
            "[ruby] the lowres plane was left open (%u KB pattern) -- closing it\n",
            (unsigned)(lr_pattern_bytes / 1024u));
        memset(lr_oam, 0, sizeof lr_oam);
        const char *e = lr_close();
        if (e)
            printf("[ruby] lowres plane: %s\n", e);
    }
    if ((((bm8_is_open() && (!bm8_enabled())) && (!rb_any_child_active())) &&
         (!py_active()))) { // モード 7 のビットマップ（64KB）も同じ保険
        printf("[ruby] the mode 7 bitmap was left open -- closing it\n");
        const char *e = bm8_close();
        if (e)
            printf("[ruby] bitmap: %s\n", e);
    }
    // Ruby が開いた面と、外部実行ファイル（Doom など）が開いた面の両方を閉じて SRAM を返す（2026-10-30）
    if (((R.bm8_opened || R.is_sgx) && (!bm8_enabled()))) {
        const char *e = bm8_close();
        if (e)
            printf("[ruby] bitmap: %s\n", e);
        R.bm8_opened = false;
    }
    if (app_fb_is_allocated()) {
        vga_set_fb_visible(R.fb_was_visible);
        // 新規再取得直後は壁紙をページ 0 へ描くため 0 ページのままにする。解放されずに残っていた場合は元のページへ戻す
        if ((!app_fb_needs_wallpaper)) {
            app_fb_set_disp(
                R.disp0); // FB のページを実行前（ファイラーの F6 / F7）へ戻す
            app_fb_set_write(R.write0);
        }
    } else {
        vga_set_fb_visible(false);
    }
    R.state = RB_CLOSED;
    filer_enter(); // 画面をファイラーへ戻す（Doom の Quit のあと、一覧が描き直されなかった。2026-10-30）
    printf("[ruby] closed\n");
}

// 書き出し（アプリ時間）: 書き込みの口が pull で取りに来る（USB の完了から。モード1 なので PSRAM をアプリ時間の外で読んでよい）
static uint32_t out_pull(uint8_t *dst, uint32_t max) {
    const uint32_t n =
        ((((R.out_len - R.out_pos) < max) ? (R.out_len - R.out_pos) : max));
    memcpy(dst, (R.out + R.out_pos), n);
    R.out_pos += n;
    return n;
}
static void out_done(bool ok, const char *why) {
    (void)why;
    R.write_ok = ok;
    R.write_done = true;
}
static void write_step(void) {
    char s[200];
    if ((!R.write_started)) {
        R.write_started = true;
        R.out_pos = 0;
        if ((!R.writer(R.out_path, R.out_len, out_pull, out_done))) {
            R.write_done = true;
            R.write_ok = false;
        }
        return;
    }
    if ((!R.write_done))
        return;
    snprintf(s, sizeof s,
             (R.write_ok ? "wrote %s (%lu bytes of bytecode)\n"
                         : "could not write %s\n"),
             R.out_path, (unsigned long)R.out_len);
    rbterm_puts(s);
    snprintf_clip(R.status, sizeof R.status, " %s  %s  %s -- press any key",
                  R.name, (R.write_ok ? "compiled" : "write failed"),
                  rb_timing_disp);
    R.status_dirty = true;
    R.state = RB_DONE;
}

static void fbpal_default(void);
static void fbpal_default16(void);
// ローレゾ面を使うモード（3〜6・8・9）か
static bool lr_screen_mode(screen_mode_t m) {
    return (((((((m == SCREEN_TEXT_LR_C8) || (m == SCREEN_TEXT_LR_C4)) ||
                (m == SCREEN_TEXT_LR)) ||
               (m == SCREEN_LR)) ||
              (m == SCREEN_TEXT_LR_M7)) ||
             (m == SCREEN_LR_M7)));
}

// set_mode の印から行き先のタイミングを選ぶ（替えないなら NULL）
static const vga_timing_t *mode_target_timing(uint32_t arg, screen_mode_t m,
                                              bool lr_256) {
    const unsigned freq_bits = ((arg & SGX_MODE_FREQ_MASK));
    const vga_timing_t *tgt_t = NULL;
    if ((freq_bits == SGX_MODE_FREQ_15K)) {
        if ((lr_256 && (m == SCREEN_LR)))
            tgt_t = vga_timing_find(VGA_FREQ_15K, 256, 224);
        if ((!tgt_t))
            tgt_t = vga_timing_find(VGA_FREQ_15K, 320, 240);
        if ((!tgt_t))
            tgt_t = vga_timing_find(VGA_FREQ_15K, 320, 200);
    } else if ((freq_bits == SGX_MODE_FREQ_24K)) {
        tgt_t = vga_timing_find(VGA_FREQ_24K, 320, 200);
        if ((!tgt_t))
            tgt_t = vga_timing_find(VGA_FREQ_24K, 640, 400);
    } else if (((freq_bits == SGX_MODE_FREQ_31K) &&
                ((arg & SGX_MODE_FREQ_MASK) != 0))) {
        tgt_t = vga_timing_find(VGA_FREQ_31K, 640, 480);
    }
    return tgt_t;
}

// ローレゾ面を入る形で開くときの、1 周・1 段の決まり
typedef struct {
    unsigned pass;    // 0 = 貸せる区画を借りない、1 = 借りる
    uint32_t keep;    // 開いたあと残す空き
    size_t lendable;  // 2 周目に借りられる大きさ
    uint8_t lr_bg;    // BG の面の数
    bool lr_text;     // テキスト面も出すモード
    bool lr_small_ok; // 16KB でよいと言われた
    bool lr_fixed;    // 決まった大きさ（16KB・8 本）だけ
} lr_fit_t;

// パターン pb で、パレットの本数を減らしながら開く。1 = 開いた、0 = 入らない、
// -1 = 閉じられなくなった（それ以上試さない）
static int lr_try_palettes(const lr_fit_t *f, uint32_t pb) {
    // 【2026-10-30】空きが LAN の受け場で 35KB と 55KB に分かれることがある。パターンだけでなく
    // パレットの本数も 64 -> 32 -> 16 -> 8 -> 5 と減らして、入る組み合わせを探す
    static const uint8_t pals[] = {LR_PALETTES, 32, 16, 8, 5};
    for (unsigned pi = 0; (pi < (sizeof pals / sizeof pals[0])); (pi++)) {
        // 【2026-11-13】1 周目（借りない）は、パターン 32KB・パレット 16 本より小さい形を試さない。テスト用アプリなど
        // （フォントにタイル 0〜255、オブジェクトの絵に 256〜）は 32KB を前提にしていて、16KB で開くとオブジェクトが
        // 出なかった（ユーザー報告）。足りなければ 2 周目で VGM の区画を借りて 32KB 以上で開く（VGM はそのプログラムの間
        // 鳴らせない。ユーザー判断）。16KB は 2 周目の最後の手段のまま
        if ((((f->pass == 0u) && (!f->lr_small_ok)) &&
             ((pb < (32u * 1024u)) || (pals[pi] < 16u))))
            continue; // 16KB でよいと言われたら 1 周目から（2026-11-13）
        // テキスト面のあるモードの 1 周目の段 0〜2 は、パレットを 16 本まで（残りをテキストの行へ。起動の状態で空きが数 KB
        // 揺れると、32・64 本で開いてテキストの行が欠けた。2026-11-13）
        if ((((f->pass == 0u) && f->lr_text) && (pals[pi] > 16u)))
            continue; // 段 3 も（テキストの行を守る）
        if ((f->lr_fixed && (pals[pi] != 8u)))
            continue; // 決まった大きさ: パレット 8 本だけ
        // 明らかに足りない組み合わせは試さない（[mem] のログを増やさない）
        const uint32_t need =
            ((((pb + (uint32_t)(((sizeof(lr_me_t) * LR_MAP_W) * LR_MAP_H) *
                                f->lr_bg)) +
               10144u) // lr_work_t x 2（lowres.c）
              + ((uint32_t)pals[pi] * (uint32_t)(sizeof(uint16_t) * LR_COLORS))));
        if (((need + f->keep) > (vmem_free_total() + f->lendable)))
            continue;
        const lr_config_t c = {pb, f->lr_bg, pals[pi]};
        if (lr_open((&c)))
            continue;
        if ((vmem_free_largest() >= f->keep)) {
            printf(
                "[ruby] lowres plane: %lu KB of patterns, %u palettes (%lu tiles), %lu B of SRAM left (kept %lu)\n",
                (unsigned long)(pb / 1024u), (unsigned)pals[pi],
                (unsigned long)(pb / 64u), (unsigned long)vmem_free_largest(),
                (unsigned long)f->keep);
            return 1;
        }
        const char *ce = lr_close();
        if (ce) {
            printf("[ruby] lowres plane: %s\n", ce);
            return -1;
        }
    }
    return 0;
}

// 残す空き f->keep の段で、パターンを 128 -> 96 -> 64 -> 32KB（-> 16KB）と減らして
// 開く。1 = 開いた、0 = 入らない、-1 = 閉じられなくなった
static int lr_try_patterns(const lr_fit_t *f, unsigned ti) {
    int stop = 0;
    // パターンは 128 -> 96 -> 64 -> 32KB。どの段でも開けなければ、最後に 16KB（256 タイル）でも試す（2026-10-31: 空きが 65KB と 15KB に
    // 割れていて、パターンとマップの 64KB が 352 バイト足りず、jumps.sgx が開けずに終わった）
    for (uint32_t pb = LR_PATTERN_BYTES; (pb >= (16u * 1024u));
         (pb = (((pb > (32u * 1024u)) ? (pb - (32u * 1024u))
                                       : (pb - (16u * 1024u)))))) {
        if ((f->lr_fixed && (pb != (16u * 1024u))))
            continue; // 決まった大きさ: 16KB まで飛ばす（どの段でも 16KB を試す）
        if ((((pb < (32u * 1024u)) && (ti < 2u)) && (!f->lr_fixed)))
            break; // 16KB は下の段（残す空き 0）だけ
        // 閉じられなくなったら外の段・周は打ち切るが、このパターンの並びは
        // 続ける（元の作りのまま）
        const int r = lr_try_palettes(f, pb);
        if ((r > 0))
            return 1;
        if ((r < 0))
            stop = -1;
    }
    return stop;
}

// ローレゾ面（モード 3〜6）を、空きに入る形で開く
static void lr_open_fitting(uint32_t arg, screen_mode_t m, bool no_text) {
    // ローレゾ面（モード 3〜6）は、ファイラーの間はアリーナの空きの最大の塊が 128KB に少し足りない（実測 126KB）。
    // パターンを 128 -> 96 -> 64 -> 32KB の順に、取れる大きさで先に開く（BG 2 面・パレット 64 本はそのまま。2026-10-17）
    // 【2026-10-28】S: のファイル読み出しは USBFAT の受け場を取らない（フラッシュをそのまま指す）ので、
    // パターンを大きめに取れる。USB のファイルを読むときは、受け場（16KB + 2KB）と名前（4KB）の余りを残す
    // 【2026-10-31】残す空きを 3 段で: USB のファイルの読み書きの分（24KB）-> 最小の受け場の分（5KB: 1KB の受け場 3KB + 名前の作業場 2.2KB。LAN を動かしていると 8KB は残せない）-> 0。
    // 上の段から順に、満たせるいちばん大きい形で開く。S: の Ruby は受け場を取らないので 0 から（SGX は USB を使うかを開く時点では
    // 分からないので残す。以前は残さず、stress.sgx がモード 3 で USB に読み書きすると全部 I/O エラーになった）
    static const uint32_t keep_tiers[] = {RB_LOWRES_RESERVE, ((5u * 1024u)),
                                          0u};
    (void)text_trim(); // 字の無い行のグリフを返してから（2026-11-13。行ごとに 1,280 B）
    lr_fit_t f;
    // SGX_MODE_LR_FIXED（ABI 5.20、2026-11-28）: パターン 16KB・パレット 8 本の形だけを試す（空いていても大きく取らない）
    f.lr_fixed = (((arg & SGX_MODE_LR_FIXED) != 0));
    f.lr_small_ok = (((((arg & SGX_MODE_LR_SMALL) != 0) ||
                       screen_lowres_allow_small) ||
                      f.lr_fixed));
    f.lr_text = ((((m != SCREEN_LR) && (m != SCREEN_LR_M7)) &&
                  (!no_text))); // テキスト面も出す（モード 3〜5・8）
    // BG の面の数: SGX ABI 5.15 の SGX_MODE_LR_ONE_BG で 1 面、5.21 の SGX_MODE_LR_BG3 / BG4 で 3・4 面（2026-11-29、α3）、
    // 3 言語は lowres_planes（screen_lowres_planes、モードを替える前に）。無ければ 2 面
    f.lr_bg = (((arg & SGX_MODE_LR_ONE_BG)
                    ? 1u
                    : ((arg & SGX_MODE_LR_BG4)
                           ? 4u
                           : ((arg & SGX_MODE_LR_BG3)
                                  ? 3u
                                  : (screen_lowres_planes ? screen_lowres_planes
                                                          : 2u)))));
    // 【2026-11-13】1 周目は VGM の合成の区画（貸せる区画）を借りずに全部の形を試し、どれも入らなければ 2 周目で借りる
    // （借りると、そのプログラムの間 VGM を鳴らせない）
    int r = 0;
    for (unsigned pass = 0; ((pass < 2u) && (r == 0)); (pass++)) {
        vmem_lend_hold((pass == 0u));
        f.pass = pass;
        f.lendable = ((pass ? vmem_lend_idle_bytes() : 0u));
        // 段 0〜2 = keep_tiers、段 3 = 残さない。【2026-11-13】テキスト面を出すモードでは、借りない 1 周目の段 0〜2 にテキストの行の分
        // （16KB = 12 行）も残す（グリフを行ごとに取るようにしたら、ローレゾ面がパレット 64 本まで取り、テキスト面の下の行が出なかった）。
        // 段 3 はテキストの行の分も残さない（それでも入らなければ 2 周目で VGM の区画を借りる）
        for (unsigned ti = ((R.src_on_sys && (!R.is_sgx)) ? 2u : 0u);
             ((ti < 4u) && (r == 0)); (ti++)) {
            if (((ti == 3u) && (!((pass == 0u) && f.lr_text))))
                break; // 段 3 は 1 周目のテキストのあるモードだけ（ほかは段 2 と同じ）
            f.keep = ((((ti < 3u) ? keep_tiers[ti] : 0u) +
                       ((((pass == 0u) && (ti < 3u)) && f.lr_text)
                            ? RB_LOWRES_TEXT_KEEP
                            : 0u)));
            r = lr_try_patterns((&f), ti);
        }
    }
    vmem_lend_hold(false);
}

// モードを替えられたあと: ローレゾの影・端末の行数・FB とテキスト面の見せ方
static void mode_after_set(screen_mode_t m, bool lr_mode, bool no_lr,
                           bool lr_was_open, bool bm8_was_open) {
    if ((lr_mode && (!no_lr))) { // モード 3〜6（2026-10-17）: 既定のパレット、ローレゾの影を初めの値に
        if ((!lr_was_open))
            R.lr_opened = true;
        if ((m == SCREEN_TEXT_LR_C8))
            fbpal_default();
        if ((m == SCREEN_TEXT_LR_C4))
            fbpal_default16();
        memset(R.lr_oam, 0, sizeof R.lr_oam);
        R.lr_ctrl = (rbm_lr_ctrl_t){{true, true}, true, {0, 0}, {0, 0}};
        memset((&R.lr_ext), 0, sizeof R.lr_ext);
        R.lr_ext.bg[0] = ((R.lr_ext.bg[1] = true));
        R.lr_dirty = true;
    }
    if (((m == SCREEN_TEXT_BM8) && (!bm8_was_open)))
        R.bm8_opened = true;
    if (sgx_full_text())
        rbterm_set_rows(RBTERM_RING); // 30 行を使う SGX アプリ
    else
        rbterm_set_rows((
            (m == SCREEN_TEXT_BM8)
                ? bm8_text_rows()
                : RBTERM_ROWS)); // モード 7 のテキストは 200 で 25 行、240 で 30 行（2026-10-23）
    vga_set_fb_visible(
        (((m == SCREEN_TEXT_FB) || (m == SCREEN_TEXT_LR_C8)) ||
         (m == SCREEN_TEXT_LR_C4))); // FB を使うモードなら FB を見せる
    if (text_is_open())
        text_enable((
            (m != SCREEN_LR) &&
            (m != SCREEN_LR_M7))); // モード 6・9 はローレゾだけ（テキスト面は出ない。出力は UART のログに）
}

// SGX_MODE_CLOSE_PLANES（ABI 5.14、2026-11-20）: 替えたあと、新しいモードで使わない面（ローレゾ面・モード 7 のビットマップ）を閉じて
// SRAM を返す。印が無ければ今までどおりプログラムの終わりまで開いたまま（モードを行き来しても絵が残る）。cpubench はローレゾのモードで
// 計ったあとモード 1 に戻ると、ローレゾ面が SRAM を持ったままで、テキスト面の字の置き場（行ごとに 1,280 B）が取れず結果の行が欠け、
// モード 7 のあとはビットマップ（64KB）が残って VGM の合成の区画が取れなかった
static void close_unused_planes(screen_mode_t m) {
    if ((lr_is_open() && (!lr_screen_mode(m)))) {
        lr_ctrl.enable = false;
        memset(lr_oam, 0, sizeof lr_oam);
        const char *le = lr_close();
        if (le)
            printf("[sgx] lowres plane: %s\n", le);
        else
            R.lr_opened = false;
    }
    if ((bm8_is_open() && (m != SCREEN_TEXT_BM8))) {
        const char *be = bm8_close();
        if (be)
            printf("[sgx] bitmap: %s\n", be);
        else
            R.bm8_opened = false;
    }
    (void)text_trim(); // 字の無い行の置き場（行ごとに 1,280 B）も返す。モード 0 でも 30 行（38KB）を持ったままだった
}

// 画面モードの頼み（RQ_MODE）。true = 表示経路を作り直した
static bool machine_rq_mode(void) {
    bool rebuilt = false;
    const uint32_t arg = (uint32_t)R.rq_arg;
    const screen_mode_t m = (screen_mode_t)(arg & 0xFF);
    const bool no_text = ((
        (arg & SGX_MODE_NO_TEXT) !=
        0)); // 外部実行ファイル（2026-10-24）: テキスト面を閉じて SRAM を空ける
    const bool small_text = (((arg & SGX_MODE_TEXT_SMALL) !=
                              0)); // mplay のモード 7: 25 行・グリフ 19 行（2026-11-10）
    const bool no_lr = (((arg & SGX_MODE_NO_LR) !=
                         0)); // ローレゾ面を開かない（SGCALC、2026-11-15）
    const bool lr_256 = ((
        (arg & SGX_MODE_LR_256) !=
        0)); // モード 6 のローレゾ面を 256x224 にする（2026-11-29、ABI 5.22）
    // モード 7 のビットマップを 320x240x8 にする（2026-12-07、ABI 5.38）
    const bool bm240 =
        ((((arg & SGX_MODE_BM240) != 0) && (m == SCREEN_TEXT_BM8)));
    if ((no_lr && lr_is_open())) {
        lr_ctrl.enable = false;
        const char *le = lr_close();
        if (le)
            printf("[sgx] lowres plane: %s\n", le);
        else
            R.lr_opened = false;
    }
    if ((no_text && text_is_open())) {
        text_enable(false);
        const char *te = text_close();
        if (te)
            printf("[sgx] text plane: %s\n", te);
    }

    const vga_timing_t *cur_t = vga_timing_current();
    const vga_timing_t *tgt_t = mode_target_timing(arg, m, lr_256);
    bool timing_changed = false;
    // 【2026-11-27】タイミングを替える前の面の様子を控える。15kHz / 24kHz の 320 幅はローレゾだけのタイミングなので、
    // screen_set_timing がローレゾ面（・ビットマップ）を開く。下の lr_was_open をそのあとで読んでいたため「前から開いていた」と見え、
    // R.lr_opened が立たず、終わっても閉じなかった（mode6_15k.sgx のあと SRAM に約 14〜72KB が残り、ファイラーの一覧の置き場が取れなかった）
    const bool lr_open_before_timing = lr_is_open(),
               bm8_open_before_timing = bm8_is_open();
    if ((tgt_t && (tgt_t != cur_t))) {
        app_fb_keep = true;
        const char *te = screen_set_timing(tgt_t);
        app_fb_keep = false;
        if (te)
            printf("[sgx] screen_set_timing: %s\n", te);
        else {
            timing_changed = true;
            rebuilt = true;
        }
    }
    if (((!lr_open_before_timing) && lr_is_open()))
        R.lr_opened = true; // タイミングの切り替えが開いた面も、このプログラムが開いたもの
    if (((!bm8_open_before_timing) && bm8_is_open()))
        R.bm8_opened = true;

    if ((((m != screen_get_mode()) || timing_changed) ||
         ((m == SCREEN_LR) && (lr_256 != screen_is_lr_256())))) {
        const bool lr_was_open = lr_is_open(), bm8_was_open = bm8_is_open();
        const bool lr_mode = lr_screen_mode(m);
        if (((lr_mode && (!no_lr)) && (!lr_was_open)))
            lr_open_fitting(arg, m, no_text);
        app_fb_keep = true; // テストパターンを描かない（Ruby が描いた中身を残す）
        bm8_set_cached_psram(((arg & SGX_MODE_BM_CACHED) != 0));
        screen_no_text = no_text;
        screen_text_small = small_text;
        screen_no_lowres = no_lr;
        screen_lr_256 = lr_256;
        screen_bm240 = bm240;
        R.rq_result = screen_set_mode(m);
        screen_bm240 = false;
        screen_lr_256 = false;
        screen_no_lowres = false;
        screen_text_small = false;
        screen_no_text = false;
        bm8_set_cached_psram(false);
        app_fb_keep = false;
        if ((!R.rq_result)) {
            mode_after_set(m, lr_mode, no_lr, lr_was_open, bm8_was_open);
            rebuilt = true; // 作り直したフレームはほかに何もしない（積み残し 35 の作法）
        }
    }
    if (((arg & SGX_MODE_CLOSE_PLANES) && (!R.rq_result)))
        close_unused_planes(m);
    return rebuilt;
}

// Machine の頼みをアプリ時間に片付ける。true = このフレームはここまで（表示経路を作り直した）
static bool machine_app_time(void) {
    // 受け取りと印は割り込みを止めた中で（頼んだ側の取り下げと同じ
    // core1 なので、これで入れ替わらない）
    const uint32_t irq = save_and_disable_interrupts();
    const uint8_t k = R.rq_kind;
    if ((k != RQ_NONE))
        R.rq_taken = true;
    restore_interrupts(irq);
    if ((k == RQ_NONE))
        return false;
    bool rebuilt = false;
    R.rq_result = NULL;
    if ((k == RQ_MODE))
        rebuilt = machine_rq_mode();
    else if ((k == RQ_FB_VISIBLE))
        vga_set_fb_visible((R.rq_arg != 0));
    else if ((k == RQ_TEXT_VISIBLE))
        text_enable((R.rq_arg != 0));
    else if ((k == RQ_DISP_PAGE))
        app_fb_set_disp(
            (unsigned)
                R.rq_arg); // 表示の切り替えはアプリ時間（フレームの境目）に
    else if ((k == RQ_WRITE_PAGE))
        app_fb_set_write((unsigned)R.rq_arg);
    else if ((k == RQ_FB_RELEASE)) {
        if (((vga_get_mode() != VGA_MODE_NONE) || vga_fb_visible()))
            R.rq_result =
                "framebuffer is in use (switch to mode 0/1/5/6/7 first)";
        else if ((!app_fb_free()))
            R.rq_result = "framebuffer is borrowed or busy";
    } else if ((k == RQ_FB_ACQUIRE)) {
        // 下位 8 ビット = ページ数、上位 = 1 ページのバイト数（0 = 600KB）
        if ((!app_fb_alloc((unsigned)(R.rq_arg & 0xFF),
                           (size_t)((uint32_t)R.rq_arg >> 8))))
            R.rq_result = "not enough PSRAM for framebuffer";
    }
    R.rq_taken = false;
    R.rq_kind = RQ_NONE;
    return rebuilt;
}

// ローレゾの影（オブジェクト・スクロール・表示）を写す（アプリ時間、2026-10-17）。1.5KB を PSRAM から SRAM へ
static void lr_apply(void) {
    if (((!R.lr_dirty) || (!lr_is_open())))
        return;
    R.lr_dirty = false;
    memcpy(lr_oam, R.lr_oam, sizeof lr_oam);
    lr_ctrl.bg_enable[0] = R.lr_ctrl.bg[0];
    lr_ctrl.bg_enable[1] = R.lr_ctrl.bg[1];
    lr_ctrl.obj_enable = R.lr_ctrl.obj;
    for (unsigned i = 0; (i < 2u); (i++)) {
        lr_ctrl.sx[i] = ((R.lr_ctrl.sx[i] & 511u));
        lr_ctrl.sy[i] = ((R.lr_ctrl.sy[i] & 511u));
    }
    for (unsigned i = 0; (i < 2u);
         (i++)) { // BG2・BG3（2026-11-29、α3）。面数より上の面は描画が見ない
        lr_ctrl.bg_enable[(2u + i)] = R.lr_ext.bg[i];
        lr_ctrl.sx[(2u + i)] = ((R.lr_ext.sx[i] & 511u));
        lr_ctrl.sy[(2u + i)] = ((R.lr_ext.sy[i] & 511u));
    }
}

// CLUT8 の既定のパレット（2026-10-17）: 0〜215 = 6x6x6 の色の立方体（i = r*36 + g*6 + b、各 0〜5）、216〜255 = 灰色 40 段
static void fbpal_default(void) {
    for (unsigned i = 0; (i < 256u); (i++)) {
        unsigned r, g, b;
        if ((i < 216u)) {
            r = (((i / 36u) * 51u));
            g = ((((i / 6u) % 6u) * 51u));
            b = (((i % 6u) * 51u));
        } else
            r = ((g = ((b = ((((i - 216u) * 255u) / 39u))))));
        R.fbpal[i] = RGB((r >> 3), (g >> 3), (b >> 3));
    }
    vga_set_palette_all(R.fbpal, 256u);
}
// CLUT4（モード 4）の既定: テキスト面と同じ PC-98 の 16 色（2026-10-17）
static void fbpal_default16(void) {
    for (unsigned i = 0; (i < 16u); (i++))
        R.fbpal[i] = text_get_palette(i);
    vga_set_palette_all(R.fbpal, 16u);
}

// 頼んで、片付くまで待つ（受け取られるまで 2 秒、片付くまで 15 秒）。外部実行ファイルはいくつものタスクから頼むので、1 つずつ（2026-10-24）
static mb_mutex_t rq_lock;
static bool rq_lock_ready;
#define RQ_WAIT_MS 2000u // 受け取られるまでの上限
#define RQ_TAKEN_MAX_MS 15000u // 受け取られたあと、片付くまでの上限
static const char *machine_request_one(uint8_t kind, int arg);
static const char *machine_request(uint8_t kind, int arg) {
    if ((!rq_lock_ready)) { // 初めの 1 回を 2 つのタスクが同時にしないように（H2-8）
        const uint32_t irq = save_and_disable_interrupts();
        if ((!rq_lock_ready)) {
            mb_mutex_init((&rq_lock), "machine rq");
            rq_lock_ready = true;
        }
        restore_interrupts(irq);
    }
    // 【2026-12-04、監査 H2-8】シグナルで MB_ERR_INTR が返ると取れていないので、取れるまでやり直す
    while ((mb_mutex_lock((&rq_lock), -1) == MB_ERR_INTR)) {
    }
    const char *r = machine_request_one(kind, arg);
    (void)mb_mutex_unlock((&rq_lock));
    return r;
}
static const char *machine_request_one(uint8_t kind, int arg) {
    R.rq_arg = arg;
    R.rq_result = NULL;
    R.rq_kind = kind;
    const uint32_t t0 = to_ms_since_boot(get_absolute_time());
    while ((R.rq_kind != RQ_NONE)) {
        (void)mb_sleep_us(
            500); // アプリのタスクがアプリ時間に片付ける（2026-10-23。以前は app_yield でループを回した）
        const uint32_t el = ((to_ms_since_boot(get_absolute_time()) - t0));
        if ((el <= RQ_WAIT_MS))
            continue;
        // 【2026-12-13】受け取られていなければ取り下げる。片付けている
        // 途中なら待つ（以前は途中でもあきらめ、遅れて終わったモードの
        // 切り替えが、あとで書いた FB のパレットを既定に戻した。次の頼みを
        // 消すこともあった）
        const uint32_t irq = save_and_disable_interrupts();
        const bool taken = R.rq_taken;
        if ((!taken))
            R.rq_kind = RQ_NONE;
        restore_interrupts(irq);
        if (((!taken) || (el > RQ_TAKEN_MAX_MS))) {
            if (taken)
                printf("[ruby] screen request %u still running after %lu ms\n",
                       (unsigned)kind, (unsigned long)el);
            return "the screen did not answer";
        }
    }
    return R.rq_result;
}

// ---- Machine の下回り（rbmach.h）。Ruby の実行の中から呼ぶ ----
int rbm_mode(void) {
    return (int)screen_get_mode();
}
const char *rbm_set_mode(int m) {
    return machine_request(RQ_MODE, m);
}
bool rbm_fb_visible(void) {
    return vga_fb_visible();
}
void rbm_set_fb_visible(bool on) {
    machine_request(RQ_FB_VISIBLE, on);
}
bool rbm_text_visible(void) {
    return text_enabled();
}
void rbm_set_text_visible(bool on) {
    machine_request(RQ_TEXT_VISIBLE, on);
}
void rbm_wait_frames(
    unsigned
        n) { // n フレーム待つ（2026-10-23: フレームの数が n 進むまで眠る。止める頼みが来たら抜ける）
    const uint32_t f0 = video_frame_count();
    while (((video_frame_count() - f0) < n)) {
        rb_stop_point();
        (void)mb_sleep_us(1000);
    }
}
uint16_t *rbm_fb(void) {
    return (uint16_t *)app_fb;
}
// 全面を埋める（2026-10-29、#38）。表示中の面をそのまま書くと、表示の取得（PSRAM の読み）が
// アプリのコアを長く待たせる。clear の間だけ FB を隠して取得を止め、32 ビットで書いてから戻す。
// 【2026-11-05 実測】Ruby mode1（FB 非表示）で 100 回 1071ms = 10.7ms/回。
// キャッシュ窓に書いて XIP キャッシュを clean する版は 3994ms = 39.9ms/回で遅いので使わない。
// DMA で書く試しも 36.7 -> 44.9ms と遅く、underrun も出たので使わない。
void rbm_fb_clear(uint32_t color) {
    if ((!app_fb))
        return;
    const bool was = rbm_fb_visible();
    if (was)
        rbm_set_fb_visible(false);
    uint32_t *fb = (uint32_t *)(void *)app_fb;
    const uint32_t words = (((uint32_t)(RBM_W * RBM_H) / 2u));
    const uint32_t pattern = (((color & 0xFFFFu) | ((color & 0xFFFFu) << 16)));
    for (uint32_t i = 0; (i < words); (i++))
        fb[i] = pattern;
    if (was)
        rbm_set_fb_visible(true);
}
uint16_t *rbm_page_fb(int p) {
    return (uint16_t *)app_fb_page((unsigned)p);
}
uint16_t rbm_rgb(unsigned r, unsigned g, unsigned b) {
    return RGB((r >> 3), (g >> 3), (b >> 3));
}
uint32_t rbm_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}
uint64_t rbm_utc_us(void) {
    const uint64_t u = rtc_utc_us();
    return ((u ? u : (rtc_build_utc_us() + time_us_64())));
}
bool rbm_clock_set(void) {
    return rtc_valid();
}
int rbm_pages(void) {
    return (int)app_fb_pages();
}
const char *rbm_fb_release(void) {
    return machine_request(RQ_FB_RELEASE, 0);
}
const char *rbm_fb_acquire(unsigned pages) {
    return machine_request(RQ_FB_ACQUIRE, (int)pages);
}
// 1 ページの大きさを指定して確保する（2026-12-08、ABI 5.39）。
// 下位 8 ビット = ページ数、上位 = バイト数（RQ_FB_ACQUIRE のハンドラが解く）。
const char *rbm_fb_acquire_ex(unsigned pages, uint32_t page_bytes) {
    return machine_request(
        RQ_FB_ACQUIRE, (int)((pages & 0xFFu) | (page_bytes << 8)));
}
int rbm_disp_page(void) {
    return (int)app_fb_disp();
}
void rbm_set_disp_page(int p) {
    machine_request(RQ_DISP_PAGE, p);
}
int rbm_write_page(void) {
    return (int)app_fb_write();
}
void rbm_set_write_page(int p) {
    machine_request(RQ_WRITE_PAGE, p);
}
uint32_t rbm_seed(void) {
    return ((time_us_32() ^ 0x9E3779B9u));
}
// 画面モード 3（2026-10-17）
int rbm_fb_bits(void) {
    const screen_mode_t m = screen_get_mode();
    return (
        ((m == SCREEN_TEXT_LR_C8) ? 8 : ((m == SCREEN_TEXT_LR_C4) ? 4 : 16)));
}
int rbm_fb_bytes(void) {
    return (((rbm_fb_bits() == 16) ? 2 : 1));
}
void rbm_fb_palette(int i, uint16_t c) {
    R.fbpal[(i & 255)] = c;
    vga_set_palette((unsigned)(i & 255), c);
} // 1 語を書くだけ（表示中でもよい）
uint16_t rbm_fb_palette_get(int i) {
    return R.fbpal[(i & 255)];
}
const uint16_t *rbm_fb_palette_table(void) {
    return R.fbpal;
} // gfx の CLUT の面のパレット（2026-11-13）
bool rbm_lr_open(void) {
    return lr_is_open();
}
// ビットマップ面（モード 7、2026-10-23）。SRAM なので Ruby のタスクから直接書く（すぐ効く）
uint8_t *rbm_bm8(void) {
    return bm8_vram();
}
void rbm_bm8_palette(int i, uint16_t native) {
    bm8_set_palette((unsigned)i, native);
}
uint16_t rbm_bm8_palette_get(int i) {
    return bm8_get_palette((unsigned)i);
}
uint8_t *rbm_lr_pattern(uint32_t *bytes) {
    *bytes = lr_pattern_bytes;
    return lr_pattern;
}
uint16_t *rbm_lr_map(int plane) {
    return lr_map[plane];
}
int rbm_lr_map_palettes(void) {
    return (((lr_palettes < LR_ME_PALS) ? (int)lr_palettes : (int)LR_ME_PALS));
}
uint16_t *rbm_lr_palette(int pal) {
    return lr_palette[pal];
}
int rbm_lr_planes(void) {
    return lr_planes;
}
int rbm_lr_palettes(void) {
    return lr_palettes;
}
rbm_lr_obj_t *rbm_lr_oam(void) {
    return R.lr_oam;
}
void rbm_lr_obj_set_transform(int i, unsigned rot, int scale) {
    if (((i < 0) || (i >= (int)RBM_LR_OBJS)))
        return;
    const uint8_t pal = (uint8_t)(R.lr_oam[i].attr2 & LR_OBJ_PAL_MASK);
    R.lr_oam[i].attr2 = lr_obj_attr2(pal, rot, scale);
}
void rbm_lr_obj_get_transform(int i, unsigned *rot, int *scale) {
    if (((i < 0) || (i >= (int)RBM_LR_OBJS))) {
        if (rot)
            *rot = 0;
        if (scale)
            *scale = 0;
        return;
    }
    if (rot)
        *rot = lr_obj_rot(R.lr_oam[i].attr2);
    if (scale)
        *scale = lr_obj_scale(R.lr_oam[i].attr2);
}
rbm_lr_ctrl_t *rbm_lr_ctrl(void) {
    return (&R.lr_ctrl);
}
void rbm_lr_commit(void) {
    R.lr_dirty = true;
}
// 面ごとの表示とスクロール（2026-11-29、α3: BG 0〜3）。BG0・BG1 は rbm_lr_ctrl() の影と同じ所。影に書くだけ（写すのは rbm_lr_commit のあと）
bool rbm_lr_bg_get(int plane, bool *on, int *sx, int *sy) {
    if (((plane < 0) || (plane >= (int)LR_MAX_PLANES)))
        return false;
    const bool lo = ((plane < 2));
    const unsigned q = ((lo ? (unsigned)plane : ((unsigned)plane - 2u)));
    if (on)
        *on = ((lo ? R.lr_ctrl.bg[q] : R.lr_ext.bg[q]));
    if (sx)
        *sx = ((lo ? R.lr_ctrl.sx[q] : R.lr_ext.sx[q]));
    if (sy)
        *sy = ((lo ? R.lr_ctrl.sy[q] : R.lr_ext.sy[q]));
    return true;
}
bool rbm_lr_bg_set(int plane, bool on, int sx, int sy) {
    if (((plane < 0) || (plane >= (int)LR_MAX_PLANES)))
        return false;
    const unsigned q =
        (((plane < 2) ? (unsigned)plane : ((unsigned)plane - 2u)));
    if ((plane < 2)) {
        R.lr_ctrl.bg[q] = on;
        R.lr_ctrl.sx[q] = (uint16_t)(sx & 511);
        R.lr_ctrl.sy[q] = (uint16_t)(sy & 511);
    } else {
        R.lr_ext.bg[q] = on;
        R.lr_ext.sx[q] = (uint16_t)(sx & 511);
        R.lr_ext.sy[q] = (uint16_t)(sy & 511);
    }
    return true;
}
// M7（画面モード 8・9、2026-11-29）。裏面への書き込みと切り替えは lowres_m7.c が持つ。
void rbm_lr_m7_set_affine(int32_t a, int32_t b, int32_t c, int32_t d,
                          int32_t tx, int32_t ty) {
    lr_m7_set_affine(a, b, c, d, tx, ty);
}
void rbm_lr_m7_set_matrix(int32_t a, int32_t b, int32_t c, int32_t d,
                          int32_t cx, int32_t cy, int32_t shx, int32_t svy) {
    lr_m7_set_matrix(a, b, c, d, cx, cy, shx, svy);
}
void rbm_lr_m7_set_line(int L, int32_t u0, int32_t v0, int32_t du, int32_t dv) {
    if ((L >= 0))
        lr_m7_set_line((unsigned)L, u0, v0, du, dv);
}
void rbm_lr_m7_clear_lines(void) {
    lr_m7_clear_lines();
}
void rbm_lr_m7_begin(void) {
    lr_m7_begin();
}
void rbm_lr_m7_commit(void) {
    lr_m7_commit();
}
void rbm_lr_m7_set_over(int mode) {
    lr_m7_set_over((unsigned)mode);
}
int rbm_lr_m7_get_over(void) {
    return (int)lr_m7_get_over();
}
void rbm_lr_m7_set_plane(int plane) {
    lr_m7_set_plane(((plane >= 0) ? (unsigned)plane : 0u));
}
int rbm_lr_m7_get_plane(void) {
    return (int)lr_m7_get_plane();
}
bool rbm_lr_m7_active(void) {
    return lr_ctrl.m7;
}
// MicroPython も同じ影（rbm_lr_*）を使う（2026-10-31）: 影を初めの値に戻す・アプリ時間に本物へ写す
void rbm_lr_shadow_reset(void) {
    memset(R.lr_oam, 0, sizeof R.lr_oam);
    R.lr_ctrl = (rbm_lr_ctrl_t){{true, true}, true, {0, 0}, {0, 0}};
    memset((&R.lr_ext), 0, sizeof R.lr_ext);
    R.lr_ext.bg[0] = ((R.lr_ext.bg[1] = true));
    R.lr_dirty = true;
}
void rbm_lr_apply(void) {
    lr_apply();
}
// ラスタオペレーションリスト（2026-10-28）。表示ラインごとの背景色・ローレゾ BG の CLUT/スクロール
void rbm_lr_raster_clear(void) {
    vga_raster_reset();
}
void rbm_lr_raster_backdrop(int y, uint16_t color) {
    if ((((y < 0) || (y >= (int)VGA_V_ACTIVE)) || (!vga_raster_ensure())))
        return; // 表は使い始めたときに取る（2026-11-13）
    vga_raster[y].backdrop = color;
    vga_raster[y].flags |= VGA_RASTER_BACKDROP;
}
void rbm_lr_raster(int plane, int y, int clut, int sx,
                   int sy) { // plane 0〜3（2・3 は別の表、2026-11-29）
    if (((((y < 0) || (y >= (int)VGA_V_ACTIVE)) || (plane < 0)) ||
         (plane >= (int)LR_MAX_PLANES)))
        return;
    vga_raster_set_lowres((unsigned)y, (unsigned)plane, (unsigned)clut, sx, sy);
}
void rbm_lr_raster_wave(int plane, const uint8_t *table, unsigned n,
                        unsigned phase) {
    if (((plane < 0) || (plane >= (int)LR_MAX_PLANES)))
        return;
    vga_raster_wave((unsigned)plane, table, n, phase);
}

// 機械の状態（読むだけ、2026-10-17）。どれも SRAM の変数を読むだけ（PSRAM・フラッシュの表を読まない）
void rbm_video_info(rbm_video_info_t *o) {
    const vga_timing_t *t = vga_timing_current();
    const uint32_t fhz = video_frame_hz_q16();
    o->timing = t->name;
    o->mode_name = screen_mode_name(screen_get_mode());
    o->fb_name = vga_mode_name(vga_get_mode());
    o->line_hz = (uint32_t)(((uint64_t)fhz * vga_timing_v_total(t)) >> 16);
    o->frame_hz_x100 = (uint32_t)(((uint64_t)fhz * 100u) >> 16);
    o->frames = video_frame_count();
    o->underrun = vga_underrun_count;
    o->fifo_stall = vga_fifo_stall_count;
    o->recover = vga_recover_count;
    o->late_start = video_late_start;
    o->late_render = video_late_render;
    o->pair_us[0] = render_pair_max_us[0];
    o->pair_us[1] = render_pair_max_us[1];
    render_lr_size((&o->lr_w), (&o->lr_h));
}
void rbm_core_stat(rbm_core_stat_t *o) {
    if ((!o))
        return;
    app_core_stat_t s;
    app_core_stat_get((&s));
    o->idle_pct_x10 = s.idle_pct_x10;
    o->busy_pct_x10 = s.busy_pct_x10;
    o->idle_us = s.idle_us;
    o->busy_us = s.busy_us;
    o->pair_max_us[0] = s.pair_max_us[0];
    o->pair_max_us[1] = s.pair_max_us[1];
    o->pairs[0] = s.pairs[0];
    o->pairs[1] = s.pairs[1];
    o->min_ready = s.min_ready;
}
void rbm_core_stat_sub(uint32_t *sub_pct_x10, uint32_t *sub_us) {
    app_core_stat_sub(sub_pct_x10, sub_us);
}
void rbm_core_stat_wait(uint32_t *wait_pct_x10, uint32_t *wait_us) {
    app_core_stat_wait(wait_pct_x10, wait_us);
}
uint32_t rbm_core_id(void) {
    return get_core_num();
}
unsigned rbm_task_info(rbm_task_info_t *out, unsigned max) {
    enum { SCAN_MAX = 32 };
    const uint32_t *scan_p[SCAN_MAX];
    uint32_t scan_n[SCAN_MAX];
    unsigned total = 0, filled = 0;
    const uint32_t s = mb_lock();
    for (mb_task_t *t = mb_task_first(); t; (t = t->all_next)) {
        if ((out && (filled < max))) {
            rbm_task_info_t *d = (&out[filled]);
            memset(d, 0, sizeof *d);
            if (t->name)
                snprintf(d->name, sizeof d->name, "%s", t->name);
            d->state = t->state;
            d->prio = t->prio;
            d->base_prio = t->base_prio;
            d->current = ((t == mb_cur));
            d->suspended = t->suspended;
            d->qmi = t->qmi;
            d->core = 1u;
            d->stack_size = t->stack_size;
            d->run_us = (uint32_t)t->run_us;
            d->switches = t->switches;
            if ((filled < SCAN_MAX)) {
                scan_p[filled] = (const uint32_t *)t->stack;
                scan_n[filled] = ((t->stack_size / 4u));
            }
            filled++;
        }
        total++;
    }
    mb_unlock(s);
    c0task_snap_t c0s[C0TASK_MAX];
    const unsigned c0n = c0task_snapshot(c0s, C0TASK_MAX);
    for (unsigned i = 0; (i < c0n); (i++)) {
        if ((out && (filled < max))) {
            rbm_task_info_t *d = (&out[filled]);
            memset(d, 0, sizeof *d);
            memcpy(d->name, c0s[i].name, sizeof d->name);
            d->state = c0s[i].state;
            d->prio = 31u;
            d->base_prio = 31u;
            d->current = c0s[i].current;
            d->suspended = c0s[i].suspended;
            d->qmi = c0s[i].qmi;
            d->core = 0u;
            d->stack_size = c0s[i].stack_size;
            d->run_us = c0s[i].run_us;
            d->switches = c0s[i].switches;
            if ((filled < SCAN_MAX)) {
                scan_p[filled] = c0s[i].stack;
                scan_n[filled] = ((c0s[i].stack_size / 4u));
            }
            filled++;
        }
        total++;
    }
    for (unsigned i = 0; ((i < filled) && (i < SCAN_MAX)); (i++)) {
        uint32_t k = 0;
        if (scan_p[i])
            while (((k < scan_n[i]) && (scan_p[i][k] == MB_STACK_FILL)))
                k++;
        out[i].stack_unused = ((k * 4u));
    }
    return total;
}
void rbm_sys_info(rbm_sys_info_t *o) {
    o->uptime_s = ((to_ms_since_boot(get_absolute_time()) / 1000u));
    o->mem_free = (uint32_t)vmem_free_total();
    o->mem_largest = (uint32_t)vmem_free_largest();
    o->usb_devices = usbkbd_device_count();
    o->hubs = usbkbd_hub_count();
    o->pads = usbpad_count();
    o->usb_reinit = usbkbd_reinit_count;
    o->usb_wedged = usbkbd_stuck_restarts;
    o->kbd = usbkbd_connected();
    o->kbd_vid = usbkbd_vid();
    o->kbd_pid = usbkbd_pid();
    o->kbd_leds = usbkbd_leds();
    o->mouse = usbmouse_state()->connected;
}
void rbm_mouse(rbm_mouse_t *o) {
    const usbmouse_state_t *m = usbmouse_state();
    o->connected = m->connected;
    o->buttons = (uint8_t)((((m->buttons & USBMOUSE_BTN_LEFT) ? 1u : 0u) |
                            ((m->buttons & USBMOUSE_BTN_RIGHT) ? 2u : 0u)) |
                           ((m->buttons & USBMOUSE_BTN_MIDDLE) ? 4u : 0u));
    o->x = m->x;
    o->y = m->y;
    o->wheel = m->wheel;
}
void rbm_tablet(rbm_tablet_t *o) {
    const usbtab_state_t *t = usbtab_state();
    *o = (rbm_tablet_t){t->connected, t->ready,        t->proximity,
                        t->tip,       t->button1,      t->button2,
                        t->tool,      t->pad,          t->x,
                        t->y,         t->pressure,     t->x_max,
                        t->y_max,     t->pressure_max, t->wheel,
                        t->name};
}
bool rbm_pad(int i, rbm_pad_t *o) {
    const usbpad_t *p =
        ((((i >= 0) && (i < USBPAD_MAX)) ? usbpad_get((unsigned)i) : NULL));
    if (((!p) || (!p->connected)))
        return false;
    o->connected = true;
    o->vid = p->vid;
    o->pid = p->pid;
    o->hat = p->hat;
    o->buttons = p->buttons;
    o->buttons_n = p->buttons_n;
    o->axes_mask = 0;
    for (unsigned a = 0; ((a < RBM_PAD_AXES) && (a < USBPAD_AXES)); (a++)) {
        o->axis[a] = p->axis[a];
        if (p->has_axis[a])
            o->axes_mask |= (uint8_t)(1u << a);
    }
    return true;
}
bool rbm_pad_ex(int i, rbm_pad_ex_t *o) {
    if (((!o) || (!rbm_pad(i, (&o->base)))))
        return false;
    const usbpad_t *p = usbpad_get((unsigned)i);
    o->buttons_raw = p->buttons_raw;
    o->layout = p->layout;
    return true;
}
bool rbm_pad_rumble(int i, int weak, int strong) {
    if ((weak < 0))
        weak = 0;
    if ((weak > 1))
        weak = 1;
    if ((strong < 0))
        strong = 0;
    if ((strong > 255))
        strong = 255;
    return usbpad_rumble((unsigned)((i < 0) ? 0 : i), (uint8_t)weak,
                         (uint8_t)strong);
}
bool rbm_msc(int i, rbm_msc_t *o) {
    const usbmsc_t *m =
        ((((i >= 0) && (i < USBMSC_MAX)) ? usbmsc_get((unsigned)i) : NULL));
    if (((!m) || (!m->connected)))
        return false;
    memcpy(o->vendor, m->vendor, sizeof o->vendor);
    o->vendor[8] = 0;
    memcpy(o->product, m->product, sizeof o->product);
    o->product[16] = 0;
    o->mb = (uint32_t)(((uint64_t)m->block_count * m->block_size) /
                       (1024u * 1024u));
    return true;
}

bool rb_app_time(void) {
    if (((!RS) || (R.state == RB_IDLE)))
        return rb_any_child_active();
    if (((R.state == RB_RUNNING) && R.is_sgx))
        sgx_app_time(); // 外部実行ファイル: 2 枚の面を写す・PCM を混ぜる（2026-10-24）
    { // 止める頼み（ESC）から 2 秒たっても外部実行ファイルが終わらない（API を呼ばないループの中など）: SIGKILL で終わらせる（2026-10-31）
        static uint32_t stop_t0;
        static bool killed;
        if ((((((R.state == RB_RUNNING) && R.is_sgx) && R.stop_req) &&
              sgx_live) &&
             (!shell_child_busy))) {
            const uint32_t now = time_us_32();
            if ((!stop_t0))
                stop_t0 = ((now | 1u));
            else if (((!killed) && ((now - stop_t0) > 2000000u))) {
                killed = true;
                sgx_force_stop();
                set_status(" stopping (forced)...");
            }
        } else {
            stop_t0 = 0;
            killed = false;
        }
    }
    if (((R.state == RB_RUNNING) && machine_app_time()))
        return true;
    if ((R.state == RB_RUNNING))
        lr_apply(); // ローレゾの影を写す（2026-10-17）
    if ((R.state == RB_CLOSED)) {
        R.state = RB_IDLE;
        return false;
    } // 作り直した次のフレーム: ファイラーへ返す
    if (((R.state == RB_DONE) &&
         R.show_term)) { // 外部実行ファイルが誤りで終わった: テキストの画面にして端末を出す（2026-10-24）
        R.show_term = false;
        R.popup = false;
        if ((!text_is_open())) {
            const char *te = text_open();
            if (te)
                printf("[sgx] text plane: %s\n", te);
        }
        if ((screen_get_mode() != SCREEN_TEXT)) {
            app_fb_keep = true;
            screen_set_mode(SCREEN_TEXT);
            app_fb_keep = false;
        }
        vga_set_fb_visible(false);
        text_enable(true);
        rbterm_set_rows(RBTERM_ROWS);
        rbterm_redraw_all();
        R.status_dirty = true;
        return true; // 作り直したフレームはほかに何もしない
    }
    if ((R.state == RB_LOADING)) {
        fload_app_time(load_chunk, NULL);
        if ((!fload_active())) {
            if ((!fload_close()))
                return true;
            if (fload_failed()) {
                rbterm_puts_err("could not read the file\n");
                set_status(" could not read the file -- press any key");
                R.state = RB_DONE;
            } else {
                R.src[R.src_len] = 0;
                R.is_mrb = rb_is_mrb(R.src, R.src_len);
                R.is_sgx = sgx_is_image(
                    R.src, R.src_len); // 外部実行ファイル（2026-10-24）
                R.is_basic = rb_is_basic_name(
                    R.name); // SG BASIC（2026-10-31）: 中身は sgbasic が自分で読む。段取りは SGX と同じ
                if (R.is_basic)
                    R.is_sgx = true;
                char s[96];
                snprintf(s, sizeof s, " %s  %s  (%s: stop)", R.name,
                         ((R.is_sgx || R.is_mrb) ? "running" : "compiling..."),
                         "ESC");
                set_status(s);
                R.state =
                    RB_READY; // 開始後に rb_work が走らせる（モード1 にしてあるので、FB は表示していない）
                rb_want_run = true;
            }
        }
    }
    if ((R.state == RB_WRITING))
        write_step();
    if (((R.state == RB_DONE) && R.close_req)) {
        close_now();
        return true;
    } // このフレームはここまで
    rbterm_draw();
    if ((R.status_dirty && (sgx_full_text() || R.popup)))
        R.status_dirty =
            false; // 30 行を使うアプリ・窓で走るものは 29 行目に描かない
    else if ((R.status_dirty && (video_app_us_left() > 200u))) {
        R.status_dirty = false;
        text_clear_row(STATUS_ROW, C_STATUS);
        text_puts_clip(0, STATUS_ROW, R.status, TEXT_COLS, C_STATUS);
    }
    return true;
}

void rb_key(int key) {
    if ((!RS))
        return;
    if (shell_child_busy) { // シェルの子を止める・一時停止する頼み（キーは子へ渡さない。R.stop_req は使わない）
        if ((key == 0x03)) {
            shell_child_stop = true;
            return;
        }
        if ((key == 0x1A)) {
            shell_child_susp = true;
            return;
        }
        if (((key == KEY_ESC) && ((!R.is_sgx) || usbkbd_key_down(0x100)))) {
            shell_child_stop = true;
            return;
        }
    }
    if (((R.state == RB_RUNNING) || (R.state == RB_READY))) {
        // 外部実行ファイルが ESC を受けたいとき（SGX_F_ESC_KEY、Doom のメニュー）は、Shift+ESC で止める（2026-10-24）
        const bool esc_is_key = (((R.is_sgx && (R.sgx_flags & SGX_F_ESC_KEY)) &&
                                  (!usbkbd_key_down(0x100))));
        if ((((key == KEY_ESC) && (!esc_is_key)) && (!R.ime_line))) {
            R.stop_req = true;
            set_status(" stopping...");
            return;
        }
        const int tagged = ((
            (R.is_sgx && app_key_from_uart)
                ? (key | 0x8000)
                : key)); // 外部実行ファイルには UART から来たかも知らせる（sgx.c が SGX_KEY_UART へ）
        if (((uint16_t)(R.key_head - R.key_tail) < RB_KEYS)) {
            R.keys[(R.key_head & (RB_KEYS - 1u))] = (uint16_t)tagged;
            R.key_head++;
        } // Ruby が取る
        return;
    }
    if ((R.state == RB_DONE))
        R.close_req = true; // 何かキー: ファイラーへ戻る（アプリ時間に閉じる）
}

// ---- 走らせる（開始後、PSRAM のスタックの上）----

#if 0 // 【2026-10-23】Ruby をタスクにしたので使わない（記録として残す）
// fn(arg) を、top から下へ伸びるスタック（limit が下限）で呼ぶ。スレッドモードのスタックを PSP に切り替え（CONTROL.SPSEL）、
// PSP と PSPLIM をそこへ向け、戻ったら MSP へ戻す（2026-10-11）。割り込みは MSP（元の SRAM のスタック）で動く:
// 入口で PSRAM へ書くのは割り込まれた側の退避（32 バイト。たいていキャッシュに当たる）だけで、割り込みの中の処理は SRAM のスタックを使う。
// 以前は MSP ごと PSRAM に切り替えていて、ライン割り込みなども PSRAM のスタックで動き、表示の乱れ（fifo_stall）の一因になった
// cppcheck-suppress-begin constParameterPointer   // 中身はアセンブラで、引数はレジスタで受ける（解析の道具には使っていないように見える）
static void __attribute__((naked, noinline)) call_on_stack(__attribute__((unused)) void (*fn)(void *), __attribute__((unused)) void *arg,
                                                          __attribute__((unused)) void *top, __attribute__((unused)) void *limit) {
    __asm volatile(
        "push {r4, r5, r6, r7, r8, lr}\n"  // MSP（SRAM）に積む
        "mrs  r4, control\n"
        "mrs  r5, psplim\n"
        "mrs  r6, psp\n"
        "movs r7, #0\n"
        "msr  psplim, r7\n"                // 下限を外してから PSP を動かす
        "msr  psp, r2\n"
        "msr  psplim, r3\n"
        "orr  r7, r4, #2\n"                // SPSEL = 1: スレッドモードは PSP
        "msr  control, r7\n"
        "isb\n"
        "mov  r8, r0\n"
        "mov  r0, r1\n"
        "blx  r8\n"
        "msr  control, r4\n"               // MSP へ戻す
        "isb\n"
        "movs r7, #0\n"
        "msr  psplim, r7\n"
        "msr  psp, r6\n"
        "msr  psplim, r5\n"
        "pop  {r4, r5, r6, r7, r8, pc}\n");
}
// cppcheck-suppress-end constParameterPointer
#endif

// 遠隔の RSTOP から: 走っているプログラムを止める（2026-12-18）。ESC を送るだけでは、ESC を自分で受ける
// 外部実行ファイル（SGX_F_ESC_KEY、Doom のメニュー）が止まらず、UART からは Shift を押せなかった
void rb_request_stop(void) {
    if (((RS != NULL) &&
         ((R.state == RB_RUNNING) || (R.state == RB_READY)))) {
        R.stop_req = true;
        set_status(" stopping...");
    } else
        rb_key(KEY_ESC); // 走っていない（終わりの画面など）: 今までどおり ESC
}

// 止める頼みを見る（子の Ruby ならその子の jb、ファイラー直接の Ruby なら R.m->jb、外部実行ファイルなら sgx_stop_point）
bool rb_stop_requested(void) {
    const rb_child_slot_t *cs = rb_cur_child();
    if (cs)
        return cs->stop_req;
    return ((RS && R.stop_req));
}
void rb_stop_point(void) {
    rb_child_slot_t *cs = rb_cur_child();
    if (cs) {
        if ((cs->stop_req && cs->inst))
            longjmp(cs->inst->jb, 1);
        return;
    }
    if ((!RS))
        return;
    if (R.is_sgx) {
        sgx_stop_point();
        return;
    }
    if ((R.stop_req && R.m))
        longjmp(R.m->jb, 1);
}

// 譲る（2026-10-23）: アプリのタスクは Ruby より高いので、譲らなくても回る。待つ所だけ少し眠る
static void yield_now(void) {
    (void)mb_sleep_us(1000);
}

// スケジューラの 1 区切り（rrt0.c の sgnano の口）: 止める頼みだけ見る
void rb_hal_after_slice(void) {
    mb_prof_count(); // VM のスライスの数（プロファイル、2026-10-23）
    rb_child_slot_t *cs = rb_cur_child();
    if (cs) {
        if ((cs->stop_req && cs->inst))
            longjmp(cs->inst->jb, 1);
        return;
    }
    if (R.stop_req)
        longjmp(R.m->jb, 1);
}

// 長い描画の途中（rbdraw.h の行ごと）。以前はここでアプリへ譲った。いまはアプリが割り込むので何もしない
void rbm_poll(void) {
}

// 走れるタスクが無い（sleep の間など）
void mrbc_hal_idle_cpu(void) {
    rb_child_slot_t *cs = rb_cur_child();
    if (cs) {
        if ((cs->stop_req && cs->inst))
            longjmp(cs->inst->jb, 1);
        yield_now();
        return;
    }
    if (R.stop_req)
        longjmp(R.m->jb, 1);
    yield_now();
}

// ---- キー入力（2026-10-16）----
// ファイラーが届けたキー（rb_key、アプリ時間）を環から取る。待つときは 1 周ずつ譲り、ESC（stop_req）なら止める
// Ruby の実行の中からだけ呼ぶ（VM もフラッシュ）ので、フラッシュに置く（SRAM を増やさない）
#define RB_COLD __attribute__((section(".text.flashcold.rbkey"), noinline))
// 【2026-12-04、監査 H2-5】いまのタスクが、前景でない Ruby の子（背景・パイプの段）か。
// そういう子はシェルと同時に走るので、Kernel#system でシェルの状態に触らせない
RB_COLD bool rb_child_is_background(void) {
    const rb_child_slot_t *cs = rb_cur_child();
    return ((cs && ((int)(cs - rb_children) != rb_fg_child)));
}
RB_COLD static int take_key(void) {
    // 背景・パイプの段の Ruby の子はキーを取らない（ただしフォアグラウンドの Ruby 子は has_sink でも取る。2026-11-27）
    const rb_child_slot_t *cs = rb_cur_child();
    if ((((cs && cs->inst) && cs->inst->has_sink) &&
         ((int)(cs - rb_children) != rb_fg_child)))
        return -1;
    if ((R.key_tail == R.key_head))
        return -1;
    const int k = R.keys[(R.key_tail & (RB_KEYS - 1u))];
    R.key_tail++;
    return k;
}
RB_COLD static int wait_key(void) {
    int k;
    while (((k = take_key()) < 0)) {
        rb_stop_point();
        yield_now();
    }
    return k;
}
RB_COLD int rbm_key(bool wait) {
    return ((wait ? wait_key() : take_key()));
}
RB_COLD void rbm_key_clear(void) {
    const rb_child_slot_t *cs = rb_cur_child();
    if ((((cs && cs->inst) && cs->inst->has_sink) &&
         ((int)(cs - rb_children) != rb_fg_child)))
        return;
    R.key_tail = R.key_head;
}
RB_COLD bool rbm_key_down(int key) {
    return usbkbd_key_down(key);
}
RB_COLD bool rbm_keyboard(void) {
    return usbkbd_connected();
}

RB_COLD static void running_status(void) {
    char s[96];
    snprintf(s, sizeof s, " %s  running  (ESC: stop)", R.name);
    set_status(s);
}

// 標準入力（gets・STDIN.read など）: 1 行ずつ打ってもらう（端末に出して、カーソルは "_"）。打ち終えた行を少しずつ渡す。
// BS で 1 文字消す、Enter で終わり（"\n" を付ける）、行の頭で Ctrl-D / Ctrl-Z なら「終わり」（0 を返す。次はまた打てる）。打てるのは ASCII の字だけ
RB_COLD static bool edit_line(void) {
    char st[96];
    snprintf(st, sizeof st,
             " %.40s  input: a line + Enter (Ctrl-D: end, ESC: stop)", R.name);
    set_status(st);
    R.in_len = ((R.in_pos = 0));
    bool eof = false;
    rbterm_echo("_", 1);
    bool ul =
        true; // 行の終わりに "_" を出している（IME が組み立てている間は消して、そこに未確定の字を置く）
    for (;;) {
        const int k = ((
            wait_key() &
            0x7FFF)); // SGX には UART から来たキーに印（0x8000、rb_key）が付いている。行の入力では外す（2026-10-31: sgbasic の REPL に UART から打てなかった）
        { // IME が先に見る（Ctrl+Space でオン・オフ、確定した字を行へ。2026-11-15）
            char c[256];
            sgx_ime_undraw();
            const bool used = ((sgx_ime_key(k, c, sizeof c) != 0));
            const unsigned cn = (unsigned)strlen(c);
            if ((cn && ((R.in_len + cn) < RB_LINE))) {
                if (ul) {
                    rbterm_back();
                    ul = false;
                }
                rbterm_echo(c, cn);
                memcpy((R.in + R.in_len), c, cn);
                R.in_len += cn;
            }
            const bool comp = sgx_ime_composing();
            R.ime_line = comp; // 組み立て中は ESC も IME へ（rb_key）
            if ((comp && ul)) {
                rbterm_back();
                ul = false;
            }
            if (((!comp) && (!ul))) {
                rbterm_echo("_", 1);
                ul = true;
            }
            if (comp)
                sgx_ime_draw_saved((TATTR(15, 0) | TATTR_UNDER));
            if (used)
                continue;
        }
        if ((k == KEY_ENTER)) {
            rbterm_back();
            R.in[(R.in_len++)] = '\n';
            break;
        }
        if ((((k == 0x04) || (k == 0x1A)) && (!R.in_len))) {
            rbterm_back();
            eof = true;
            break;
        }
        if ((k == KEY_BS)) {
            if (R.in_len) {
                rbterm_back();
                rbterm_back();
                while ((R.in_len &&
                        (((uint8_t)R.in[(R.in_len - 1u)] & 0xC0u) == 0x80u)))
                    R.in_len--; // UTF-8 の 1 字（IME で打った字）
                if (R.in_len)
                    R.in_len--;
                rbterm_echo("_", 1);
            }
            continue;
        }
        if ((((k >= 0x20) && (k < 0x7F)) && (R.in_len < RB_LINE))) {
            const char c = (char)k;
            rbterm_back();
            rbterm_echo((&c), 1);
            rbterm_echo("_", 1);
            R.in[(R.in_len++)] = c;
        }
    }
    sgx_ime_undraw();
    R.ime_line = false;
    unsigned typed =
        0; // 打った行を出し直す（UART のログにも。画面の字は消して書き直す）。字の数（UTF-8 の続きは数えない）
    if ((!eof))
        for (unsigned i = 0; ((i + 1u) < R.in_len); (i++))
            if ((((uint8_t)R.in[i] & 0xC0u) != 0x80u))
                typed++;
    for (unsigned i = 0; (i < typed); (i++))
        rbterm_back();
    if ((!eof))
        rbterm_write(R.in, R.in_len);
    running_status();
    return (!eof);
}
RB_COLD unsigned rb_stdin_read(unsigned char *buf, unsigned max) {
    if ((!max))
        return 0;
    if (rbterm_sink_has_in()) { // シェルの stdin（パイプ・リダイレクト・端末）から
        const int n = rbterm_sink_read(buf, max);
        return (((n > 0) ? (unsigned)n : 0));
    }
    if (((!RS) || (R.state != RB_RUNNING)))
        return 0;
    if (((R.in_pos >= R.in_len) && (!edit_line())))
        return 0;
    unsigned n = ((R.in_len - R.in_pos));
    if ((n > max))
        n = max;
    memcpy(buf, (R.in + R.in_pos), n);
    R.in_pos += n;
    return n;
}

// REPL（2026-10-30）: VM を開いたまま 1 行ずつ。続きが要る（def・if・do など）ときは ".. " で次の行を待つ。
// 空の行は続きをやめる。Ctrl-D（行の頭）か ESC で終わり
// シェルの子の REPL: 1 行をシェルの入り口（端末なら sgsh の行の編集。IME・履歴つき）から読む（2026-11-15）。
// 以前は自前の edit_line で読んでいて、sink の間は打った字が描かれず、シェルの IME も通らなかった
static bool sink_line(void) {
    R.in_len = ((R.in_pos = 0));
    for (;;) {
        unsigned char c;
        if ((rbterm_sink_read((&c), 1) <= 0))
            return ((R.in_len != 0)); // 終わり（Ctrl-D）
        if ((c == '\r'))
            continue;
        if ((R.in_len < RB_LINE))
            R.in[(R.in_len++)] = (char)c;
        if ((c == '\n'))
            return true;
    }
}

static void run_repl(void) {
    char err[160];
    rbterm_puts(
        "\nmruby 4.0 REPL -- Ruby を 1 行ずつ。Ctrl-D か ESC で終わり\n");
    for (;;) {
        rbterm_puts((R.repl_len ? ".. " : ">> "));
        if ((rbterm_sink_has_in() ? (!sink_line()) : (!edit_line())))
            break;
        unsigned n = R.in_len;
        if ((n && (R.in[(n - 1u)] == '\n')))
            n--;
        if ((!n)) {
            R.repl_len = 0;
            continue;
        } // 空の行: 続きをやめる
        if (((((unsigned)R.repl_len + n) + 1u) >= sizeof R.repl_line)) {
            rbterm_puts_err("line too long\n");
            R.repl_len = 0;
            continue;
        }
        memcpy((R.repl_line + R.repl_len), R.in, n);
        R.repl_len = (uint16_t)(R.repl_len + n);
        R.repl_line[(R.repl_len++)] = '\n';
        bool more = false;
        if (rb_repl_eval(R.repl_line, R.repl_len, (&more), err, sizeof err)) {
            R.repl_len = 0;
        } else if (more) {
            // 続きの行を待つ（R.repl_line はそのまま）
        } else {
            rbterm_puts_err("SyntaxError: ");
            rbterm_puts_err(err);
            rbterm_puts_err("\n");
            R.repl_len = 0;
        }
    }
    rbterm_puts("\n");
}

// fd 2（STDERR）は stderr として流す（2026-11-06 の精査で直した。以前は fd を見ずに stdout へ書いていて、シェルの
// パイプ・2> で stderr が stdout に混ざった）。シェルの行き先が無いときは、どちらも画面の端末へ
int mrbc_hal_write(int fd, const void *buf, int nbytes) {
    if ((nbytes > 0)) {
        if ((fd == 2))
            rbterm_write_err((const char *)buf, (unsigned)nbytes);
        else
            rbterm_write((const char *)buf, (unsigned)nbytes);
    }
    return nbytes;
}

void mrbc_hal_abort(const char *s) {
    rbterm_puts_err("\nmruby/c abort: ");
    if (s)
        rbterm_puts_err(s);
    rbterm_puts_err("\n");
    rb_child_slot_t *cs = rb_cur_child();
    if ((cs && cs->inst))
        longjmp(cs->inst->jb, 2);
    longjmp(R.m->jb, 2);
}

// ファイル操作のクラスを定め、前置き（Ruby）をコンパイルしてその場で走らせる。前置きのバイトコードはヒープに置いたまま
// （定めたメソッドがバイトコードの中を指す）。実行のたびに作る（実行の終わりにヒープごと消すので）
#if SGNANO_RUBY_MRUBY
static bool run_prelude(char *err, unsigned errn) {
    return rb_core_files_init(R.cwd, err, errn);
} // mruby 版: ファイル操作（Machine は rb_core_init で）
#else
static bool run_prelude(char *err, unsigned errn) {
    if ((!rbfile_init(NULL, R.cwd))) {
        snprintf(err, errn, "no PSRAM");
        return false;
    }
    rbmachine_init(NULL);
    const uint32_t t0 = time_us_32();
    uint32_t pl = 0;
    rb_tick_feed_set((unsigned)rb_vm_slot(), true);
    const uint8_t *pre = rb_compile(
        rbfile_prelude, (uint32_t)strlen(rbfile_prelude), (&pl), err, errn);
    rb_tick_feed_set((unsigned)rb_vm_slot(), false);
    if (((!pre) || (!rb_run_now(pre, err, errn))))
        return false;
    printf("[ruby] prelude %lu bytes of bytecode in %lu ms, cwd %s\n",
           (unsigned long)pl, (unsigned long)((time_us_32() - t0) / 1000u),
           R.cwd);
    return true;
}
#endif

static void run_main(void *arg) {
    (void)arg;
    run_mem_t *m = R.m;
    R.exec_exit = false;
    char err[160];
    const int why = setjmp(m->jb);
    if ((!why)) {
        rb_tick_start();
        rb_core_init(cached(m->heap), RB_HEAP_INIT_BYTES, cached(m->symtab));
#if SGNANO_RUBY_MRUBY
        { // ARGV（シェルの run / mruby の引数）
            const char *av[4] = {NULL, NULL, NULL, NULL};
            for (int i = 0; ((i < R.sgx_argc) && (i < 4)); (i++))
                av[i] = R.sgx_args[i];
            rb_core_set_argv(R.sgx_argc, av);
        }
#endif
        if ((((!R.compile_only) && (!R.check_only)) &&
             (!run_prelude(
                 err,
                 sizeof err)))) { // ファイル操作のクラス（SPEC_rubyfile.md）
            rbterm_puts_err("could not set up File/Dir: ");
            rbterm_puts_err(err);
            rbterm_puts_err("\n");
            R.exit_code = 1;
            goto out;
        }
        if (R.repl) {
            run_repl();
            goto out;
        } // 対話（2026-10-30）
        if ((R.check_only && R.is_mrb)) {
            rbterm_puts("Syntax OK\n");
            goto out;
        } // .mrb はそのまま（走らせない）
        const uint8_t *src = cached(R.src);
        const uint8_t *mrb = src;
        if ((!R.is_mrb)) {
            const uint32_t t0 = time_us_32();
            uint32_t ml = 0;
            rb_tick_feed_set(0u, true); // コンパイルは区切りが無い（アプリのループへ譲れない）: 割り込みでウォッチドッグを撫でる
            mrb = rb_compile((const char *)src, R.src_len, (&ml), err,
                             sizeof err);
            rb_tick_feed_set(0u, false);
            rb_compile_us = ((time_us_32() - t0));
            rb_compiled = true;
            printf(
                "[ruby] compiled %lu bytes -> %lu bytes of bytecode in %lu ms\n",
                (unsigned long)R.src_len, (unsigned long)ml,
                (unsigned long)(rb_compile_us / 1000u));
            if ((!mrb)) {
                rbterm_puts_err("SyntaxError: ");
                rbterm_puts_err(err);
                rbterm_puts_err("\n");
                R.exit_code = 1;
                goto out;
            }
            if (R.check_only) { // 文法だけ（mruby -c）
                rbterm_puts("Syntax OK\n");
                goto out;
            }
            if (R.compile_only) { // コンパイルだけ: バイトコードを写して（ヒープは返す）、アプリ時間に書き出す
                R.out = pmem_alloc(ml, 4, VMEM_PLANE, "ruby mrb out");
                if ((!R.out)) {
                    rbterm_puts_err("no PSRAM for the bytecode\n");
                    R.exit_code = 1;
                    goto out;
                }
                memcpy(R.out, mrb, ml);
                R.out_len = ml;
                goto out;
            }
            running_status();
        }
        if ((!rb_load(mrb, err, sizeof err))) {
            rbterm_puts_err(err);
            rbterm_puts_err("\n");
            R.exit_code = 1;
            goto out;
        }
        rb_run_t0 = time_us_32();
        rb_ran = true; // 走り始め（読み込み・コンパイルを済ませたあと）
#if SGNANO_RUBY_MRUBY
        if (((!rb_vm_run()) && (!R.exit_code)))
            R.exit_code = 1;
#else
        mrbc_run();
#endif
    } else if ((why == 3)) {
        // Kernel#exec: 終了番号は rb_mrb_exit_with_status が入れてある
    } else {
        R.exit_code = 1;
        rbterm_puts(((why == 1) ? "\n[stopped]\n" : "\n[aborted]\n"));
    }
out:
    userio_pio2_release(
        userio_current_owner()); // Ruby が PIO2 を持っていたら片づける（SGX の外は -2）
    gfx_sys_release_owner(
        gfx_sys_current_owner()); // 描画の画像と状態（2026-11-13）
    rb_tick_stop();
    rb_tick_feed_set(0u, false); // ファイラーの Ruby（枠 0）の分だけ（子の分は残す。監査 M2-12）
    rb_tick_feed_set(8u, false);
}

// Ruby のタスク（2026-10-23）。スタックは PSRAM（キャッシュの窓）。終われば MB_T_DEAD になり、アプリのタスクが後片づけする
static void rb_task(void *arg) {
    (void)arg;
    run_main(NULL);
    rbterm_unbind_task(mb_self());
}

// Kernel#exec: コマンドを走らせ、その終了番号で mruby を終える（2026-11-03）。
// プロセスを置き換えられないので、run_main の setjmp へ戻る（why = 3）。
void rb_mrb_exit_with_status(int status) {
    rb_child_slot_t *cs = rb_cur_child();
    if ((cs && cs->inst)) {
        cs->exit_code = status;
        cs->inst->exec_exit = true;
        longjmp(cs->inst->jb, 3);
    }
    if (((!RS) || (!R.m)))
        return;
    R.exit_code = status;
    R.exec_exit = true;
    longjmp(R.m->jb, 3);
}

// 開始後の長い仕事（filer_work から）。始めるとき: メモリを用意してタスクを作り、すぐ戻る。走っている間: タスクが終わったか見る
void rb_work(void) {
    if (sgx_live) { // 外部実行ファイル: 入口のプログラムが終わったら後片づけ
        if ((!sgx_session_alive())) {
            sgx_live = false;
            rb_want_run = false;
            rb_finish();
        }
        return;
    }
    if (rb_task_live) { // 走っている: 終わったら後片づけ（rb_want_run は立てたまま、毎周ここへ来る）
        if ((rb_tcb.state == MB_T_DEAD)) {
            rb_task_live = false;
            rb_want_run = false;
            rb_finish();
        }
        return;
    }
    rb_want_run = false;
    if ((R.state != RB_READY))
        return;
    R.state = RB_RUNNING;
    render_park_count = ((render_park_timeouts = ((render_park_us = 0))));
    rb_compiled = ((rb_ran = false));
    rb_compile_us = ((rb_run_us = 0));
    rb_timing[0] = ((rb_timing_disp[0] = 0));
    if (R.is_sgx) {
        // 【2026-11-30】別の SGX アプリの申し送り: SGX の像とヒープを SRAM に取る前に、常駐モジュール
        // （pad/ufi/iso）をフラッシュへ下ろして空きを増やす（DYN HOLD と同じ状態）。全部下りるまで
        // RB_READY のまま待つ（次のアプリ時間にまたここへ来る）。
        sgx_dynhold_begin();
        if ((!dynload_all_in_flash())) {
            R.state = RB_READY;
            rb_want_run = true;
            return;
        }
        sgx_start_task();
        return;
    }
    // 【2026-12-05】Ruby では常駐モジュールを下ろさない（一度下ろす形にしたが、走っている間 USB の
    // タスクがパッド・CD の部品をフラッシュから読み、Ruby のフラッシュの読み出しとぶつかって計算が約
    // 16% 遅くなった: MANDEL.RB 0.512 -> 0.595 秒。ユーザー判断で戻した）
    // FB を表示している間は、取得（PSRAM -> リング）の間 core1 を待たせる（2026-10-11）。Ruby の VM（フラッシュ）・ヒープ（PSRAM）が QMI を使うのと
    // 取得が重なると表示が乱れた（underrun 約 5 万・作り直し 8 回 / 4 秒）。実行の間ずっと
    render_park_on = true;
    run_mem_t *m = pmem_alloc(sizeof *m, 8, VMEM_HEAP_HIGH, "ruby run");
    if (m) {
        m->heap = pmem_alloc(RB_HEAP_INIT_BYTES, 8, VMEM_HEAP_LOW, "ruby heap");
        if ((!m->heap))
            m->heap =
                pmem_alloc(RB_HEAP_INIT_BYTES, 8, VMEM_HEAP_HIGH, "ruby heap");
        m->symtab = pmem_alloc(rb_core_symtab_bytes(), 8, VMEM_HEAP_HIGH,
                               "ruby symbols");
        m->stack = pmem_alloc(RB_STACK_BYTES, 8, VMEM_HEAP_HIGH, "ruby stack");
    }
    if (((((!m) || (!m->heap)) || (!m->symtab)) || (!m->stack))) {
        rbterm_puts_err("not enough PSRAM to run\n");
        R.m = m;
        rb_finish();
        return;
    }
    R.m = m;
    xip_cache_invalidate_range(xip_off(cached(m->heap)),
                               RB_HEAP_INIT_BYTES); // 古い行を捨てる
    xip_cache_invalidate_range(xip_off(cached(m->symtab)),
                               round_line(rb_core_symtab_bytes()));
    if (R.src) // REPL はソースを持たない（2026-10-30）
        xip_cache_invalidate_range(
            (xip_off(cached(R.src)) & (~(uintptr_t)(XIP_CACHE_LINE_SIZE - 1u))),
            round_line(((R.src_len + 1u) + XIP_CACHE_LINE_SIZE)));
    xip_cache_invalidate_range(xip_off(cached(m->stack)), RB_STACK_BYTES);
    rb_t0 = time_us_32();
    printf("[ruby] run %s (%lu bytes, %s)\n", R.name, (unsigned long)R.src_len,
           (R.is_mrb ? "bytecode" : "source"));
    // スタックもキャッシュの窓で（割り込みの入口の退避もキャッシュへ）。M33BEATOS がスタックを 0xA5A5A5A5 で塗る（最高水位を測るのに使う）
    if ((mb_task_create((&rb_tcb), "ruby", rb_task, NULL, cached(m->stack),
                        RB_STACK_BYTES, RB_TASK_PRIO) != MB_OK)) {
        rbterm_puts_err("could not start the Ruby task\n");
        rb_finish();
        return;
    }
    rb_task_live = true;
    rb_want_run = true; // 終わるまで毎周 rb_work（終わりを見る）
}

// 外部実行ファイル（2026-10-24）: 像を置いて番地を直し、入口のタスクを作る（src/sgx/sgx.c。アプリのタスク）
int sgbasic_builtin_main(const void *api, int argc,
                         char **argv); // src/basic/fw/sgb_fw.c
int sgsh_builtin_main(const void *api, int argc,
                      char **argv); // src/shell/sh_main.c
// 名前が SG BASIC のもの（.bas = 文字のプログラム、.sgb = sgbasic が組んだもの）か
static bool rb_is_basic_name(const char *n) {
    const char *dot = strrchr(n, '.');
    if ((!dot))
        return false;
    char e[5] = {0};
    for (int i = 0; ((i < 4) && dot[(1 + i)]); (i++))
        e[i] = (char)(((dot[(1 + i)] >= 'a') && (dot[(1 + i)] <= 'z'))
                          ? (dot[(1 + i)] - 32)
                          : dot[(1 + i)]);
    return (((!strcmp(e, "BAS")) || (!strcmp(e, "SGB"))));
}
static void sgx_start_task(void) {
    render_park_on =
        true; // FB を表示する間は、取得の間 core1 を待たせる（Ruby と同じ）
    char dir[264], name[40];
    rb_path_parent(R.sgx_path, dir, sizeof dir);
    if ((R.is_sgcalc || R.is_tracker))
        snprintf(dir, sizeof dir, "%s",
                 R.cwd); // 埋め込んだ像のフォルダはファイラーのいまのフォルダ
    const char *av[4] = {NULL, NULL, NULL, NULL};
    for (int i = 0; ((i < R.sgx_argc) && (i < 4)); (i++))
        av[i] = R.sgx_args[i];
    const char *e;
    if (R.is_shell) { // シェル（2026-11-01）: ESC はシェルが受ける（行を消す）。止めるのは Shift+ESC
        const char *sav[1] = {
            R.is_shell_script
                ? R.sgx_path
                : R.cwd}; // argv[1] = スクリプトのパス、対話なら始めのフォルダ（argv[0] はファームが置く名前）
        snprintf(name, sizeof name, "sgsh");
        e = sgx_session_start_builtin(sgsh_builtin_main, "sgsh", (128u * 1024u),
                                      SGX_F_ESC_KEY, "SGSH", dir, 1, sav);
    } else if (
        R.is_basic) { // SG BASIC（2026-10-31）: ファームの中の sgbasic に .bas のパスを渡す（像は読み込まない）
        const char *bav[1] = {R.sgx_path};
        snprintf(name, sizeof name, "SG BASIC");
        e = sgx_session_start_builtin(sgbasic_builtin_main, "SG BASIC",
                                      (256u * 1024u), SGX_F_WAIT_KEY, "SGBASIC",
                                      dir, 1, bav);
    } else if (R.is_sgcalc) { // ファームに埋め込んだ SGCALC（2026-11-04）
        snprintf(name, sizeof name, "SGCALC");
        e = sgx_session_start(sgcalc_image, sgcalc_image_size, "SGCALC", dir,
                              R.sgx_argc, av, name, sizeof name);
    } else if (
        R.is_tracker) { // ファームに埋め込んだ SGNO TRACKER（2026-11-04）
        snprintf(name, sizeof name, "SGNO TRACKER");
        e = sgx_session_start(tracker_image, tracker_image_size, "SGNO TRACKER",
                              dir, R.sgx_argc, av, name, sizeof name);
    } else if (R.is_com) { // .com: ファームに埋め込んだ comrun で走らせる（2026-12-15）
        const char *cav[5];
        int cavc = 0;
        cav[cavc++] = R.sgx_path;
        for (int i = 0; ((i < R.sgx_argc) && (cavc < 5)); i++)
            cav[cavc++] = R.sgx_args[i];
        snprintf(name, sizeof name, "comrun");
        sgx_cpu_format_clear();
        e = sgx_session_start(comrun_image, comrun_image_size, "comrun", dir,
                              cavc, cav, name, sizeof name);
    } else if (
        R.sgx_file) { // ファイルの .sgx（2026-11-06）: 置き場へ直に読む（大きさの上限は SGX_LOAD_MAX）
        e = sgx_session_start_file(R.sgx_path, dir, R.sgx_argc, av, name,
                                   sizeof name);
    } else
        e = sgx_session_start(R.src, R.src_len, R.sgx_path, dir, R.sgx_argc, av,
                              name, sizeof name);
    free_src(); // 写したので返す
    if (e) {
        rbterm_puts_err(e);
        rbterm_puts_err("\n");
        R.is_sgx = false;
        render_park_on = true;
        R.state = RB_DONE;
        sgx_dynhold_end();
        set_status(" could not start -- press any key");
        return;
    }
    R.sgx_flags = sgx_flags();
    snprintf(
        R.prog, sizeof R.prog, "%s",
        name); // 見出しの名前は別に持つ（状態の行はファイルの名前と並べる。2026-10-25）
    rb_t0 =
        time_us_32(); // 走り始め（読み込んで番地を直し、入口のタスクを作ったあと）
    rb_ran = true;
    sgx_live = true;
    rb_want_run = true;
}
static void sgx_finish(void) {
    sgx_session_end();
    sgx_dynhold_end(); // 常駐モジュールを、SGX の前に戻す（2026-11-30）
    R.exit_code = sgx_session_code();
    // 【2026-11-20、#70】終わったあとも関所は立てたまま。FB を出したまま「何かキーで」を待つ間に下ろすと、core1 の PSRAM と
    // FB の取得がぶつかり fifo_stall が出続けた（lowres.bas で 10 秒 +233）。ファイラーもいつも立てている（filer_enter）
    render_park_on = true;
    rb_run_us = ((
        time_us_32() -
        rb_t0)); // 実行の終わりは「finished」を出す直前（2026-10-25 ユーザー指示。ほかのタスクの後片づけも入る）
    printf("[sgx] %s ended (code %d) in %lu ms\n", R.name, R.exit_code,
           (unsigned long)(rb_run_us / 1000u));
    make_timing();
    char s[192], who[112];
    const char *const fmt = (R.is_com ? sgx_cpu_format() : NULL);
    if (fmt) // どの CPU のどの形式を走らせたか（2026-12-17 ユーザー指示）
        snprintf(who, sizeof who, "%s (%s)", R.name, fmt);
    else if ((R.prog[0] && strcmp(R.prog, R.name) != 0))
        snprintf(who, sizeof who, "%s (%s)", R.name, R.prog);
    else
        snprintf(who, sizeof who, "%s", R.name);
    snprintf_clip(s, sizeof s, " %s  finished (%d)  %s -- press any key", who,
                  R.exit_code, rb_timing_disp);
    set_status(s);
    R.state = RB_DONE;
    // ファイラーから comrun で走らせた実行ファイル（.COM / .68K / .X /
    // .OS9）は、終了コード 0 でも画面を残して何かキーを待ち、
    // 29 行目に実行時間を出す（2026-12-17）。戻ったあともファイラーの
    // 29 行目に名前と時間を残す。`.CSH`（sgsh のスクリプト）と、画面を
    // テキストのまま使う外部 `.SGX`（M33 の crossbench など）も同じく
    // 残して待つ（2026-12-17）。
    const bool console_sgx =
        (R.sgx_file && (screen_get_mode() == SCREEN_TEXT));
    if ((R.is_com || R.is_shell_script || console_sgx)) {
        R.show_term = true;
        snprintf_clip(
            rb_timing_note, sizeof rb_timing_note, "%s  %s", who,
            rb_timing_disp);
        rb_note_pending = ((rb_timing[0] != 0));
    } else if (((!R.exit_code) && (R.sgx_flags & SGX_F_WAIT_KEY))) {
        // 画面をそのままにして何かキーを待つ（SGX_F_WAIT_KEY、2026-10-25: 文字や絵を出して終わるプログラムで、すぐ戻ると見えなかった）
    } else if ((!R.exit_code)) {
        R.close_req = true;
        snprintf_clip(
            rb_timing_note, sizeof rb_timing_note, "%s  %s", who,
            rb_timing_disp); // 状態の行は見えないので、ファイラーの 29 行目に（2026-10-25）
        rb_note_pending = ((rb_timing[0] != 0));
    } else {
        R.show_term = true;
        printf("[sgx] showing the terminal (the program ended with %d)\n",
               R.exit_code);
    }
}

// 後片づけ（アプリのタスク。Ruby のタスクは終わっている）
static void rb_finish(void) {
    rb_tick_irq_reset(0); // 監査 M2-11
    if (R.is_sgx) {
        sgx_finish();
        return;
    }
    run_mem_t *m = R.m;
    if ((((m && m->heap) && m->symtab) && m->stack)) {
#if SGNANO_RUBY_MRUBY
        sndseq_end_all(); // 音（Sound）: 曲を止めて曲データを返し、消音に戻す（ESC で止めたときも）
        music_stop(); // 音楽の口（Music、2026-11-11）: VGM/MP3 も止める
        snd_close();
#endif
        const uint8_t *stk = cached(m->stack);
        xip_cache_clean_range(xip_off(stk), RB_STACK_BYTES);
        uint32_t total = 0, used = 0, fr = 0, frags = 0;
        rb_heap_stat((&total), (&used), (&fr), (&frags));
        unsigned low =
            0; // スタックの最高水位（塗った 0xA5 が残っていない所まで。書き戻したあとキャッシュを通らない窓で読む）
        while (((low < RB_STACK_BYTES) && (m->stack[low] == 0xA5)))
            low++;
        printf(
            "[ruby] finished in %lu ms, heap used %lu of %lu, stack used %u of %u\n",
            (unsigned long)((time_us_32() - rb_t0) / 1000u),
            (unsigned long)used, (unsigned long)total, (RB_STACK_BYTES - low),
            RB_STACK_BYTES);
#if SGNANO_RUBY_MRUBY
        if (rb_core_heap_corrupt()) {
            printf(
                "[ruby] a heap block header is corrupt -- freeing the pool without mrb_close\n");
            rb_core_abandon();
        } else {
            rb_core_cleanup();
        }
#else
        rbfile_finish(); // 閉じていないファイルを書き出す（ESC で止めたときも。CRuby も終わるときに書き出す）
        mrbc_cleanup(); // スケジューラの表・記号の表・ヒープを消す（次の実行のため）
#endif
        xip_cache_clean_range(
            xip_off(cached(m->heap)),
            RB_HEAP_INIT_BYTES); // キャッシュに残った書き込みを PSRAM へ
        xip_cache_clean_range(xip_off(cached(m->symtab)),
                              round_line(rb_core_symtab_bytes()));
    }
    R.m = NULL;
    if (m) {
        if (m->stack)
            pmem_free(m->stack);
        if (m->symtab)
            pmem_free(m->symtab);
        if (m->heap)
            pmem_free(m->heap);
        pmem_free(m);
    }
    free_src();
    render_park_on =
        true; // 終わったあとも立てたまま（sgx_finish と同じ。2026-11-20、#70）
    if (render_park_count)
        printf(
            "[ruby] the display fetch held the app core (core1) %lu times, %lu ms in all (%lu late)\n",
            (unsigned long)render_park_count,
            (unsigned long)(render_park_us / 1000u),
            (unsigned long)render_park_timeouts);
    if ((R.compile_only && R.out)) {
        make_timing();
        R.state = RB_WRITING;
        set_status(" writing the bytecode...");
        return;
    }
    if (rb_ran)
        rb_run_us = ((
            time_us_32() -
            rb_run_t0)); // 実行の終わりは「finished」を出す直前（2026-10-25 ユーザー指示。止めたときも）
    make_timing();
    char s[160];
    snprintf_clip(s, sizeof s, " %s  finished  %s -- press any key", R.name,
                  rb_timing_disp);
    set_status(s);
    R.state = RB_DONE;
}
