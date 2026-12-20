// 外部実行ファイル（SGX）（2026-10-24、docs/sgx_abi.md）。説明は sgx.h。
// 像は再配置できる（番地 0 に結び、再配置の表を持つ）。PSRAM のアリーナに置いて番地を直す。いくつものプログラム（spawn）・タスク（task_create）を同時に走らせる。
// API の表の関数はプログラムのタスク（M33BEATOS の優先度 9〜29）から呼ばれ、呼んだタスクからプログラムを引く。中身は Ruby の Machine と同じ下回り（rbmach.h・rbdraw.h・rbterm・rbfs）。
// 画面の頼み（モード・表示・ページ）はアプリ時間に片付ける（rbrun.c の machine_request）。ファイルは usb_lock の中で（rbfs）。
// フラッシュに置く（Ruby の VM と同じく、走っている間は FB の取得の間 core1 を待たせる: render_park_on）
#include "gfx/gfx_sys.h"
#include "sgx/sgx_fmt.h"
#include "sgx/sgx_strtod.h"
#include "sgx/sgx.h"
#include "sgx/cpu_guess.h"
#include "sgx/sgx_file_select.h"
#include "sgx/sgx_char_select.h"
#include "ipc/ipc.h"
#include "hardware/watchdog.h"
#include "sgx_api.h"
#include "ruby/rbmach.h"
#include "ruby/rbdraw.h"
#include "ruby/rbterm.h"
#include "ruby/rbfs.h"
#include "ruby/rbpath.h"
#include "ruby/rbrun.h"
#include "ruby/rbchild.h"
#include "python/pyrun.h"
#include "sgx/sgx_macro.h"
#include "filer/filer.h"
#include "filer/fstr.h"
#include "filer/sjis.h"
#include "filer/ime.h"
#include "filer/imecand.h"
#include "input/keycode.h"
#include "video/text.h"
#include "video/font.h"
#include "video/video.h"
#include "video/vga.h"
#include "video/bitmap8.h"
#include "video/screen.h"
#include "video/lowres.h"
#include "video/mcursor.h"
#include "audio/audio.h"
#include "audio/adcin.h"
#include "board/board.h"
#include "audio/sndmgr.h"
#include "audio/sndseq.h"
#include "audio/music/music.h"
#include "midi/midi.h"
#include "gpio/userio.h"
#include "input/usbkbd.h"
#include "input/usbufi.h"
#include "mem/vmem.h"
#include "mem/appmem.h"
#include "net/netsock.h"
#include "storage/sysdisk.h"
#include "net/tlsclient.h"
#include "sgx/sgx_fft.h"
#include "sgx/sgx_store.h"
#include "archive/arcfw.h"
#include "sgx/sgx_ovl_fw.h"
#include "fs/fs_int.h"
#include "dsp/fft_work.h"
#include "app/app.h"
#include "core0/c0task.h"
#include "m33beatos.h"
#include "mb_port.h" // MB_STACK_FILL（a_task_info がスタックの塗り残しをロックの外で数える）
#include "psram/psram.h"
#include "hardware/sync.h"
#include "hardware/xip_cache.h"
#include "pico/stdlib.h"
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(((sizeof(sgx_lr_obj_t) == sizeof(rbm_lr_obj_t)) &&
                (sizeof(sgx_lr_ctrl_t) == sizeof(rbm_lr_ctrl_t))),
               "lowres types");
_Static_assert(((sizeof(sgx_video_info_t) == sizeof(rbm_video_info_t)) &&
                (sizeof(sgx_sys_info_t) == sizeof(rbm_sys_info_t))),
               "info types");
_Static_assert((sizeof(sgx_core_stat_t) == sizeof(rbm_core_stat_t)),
               "core_stat types");
_Static_assert((sizeof(sgx_task_info_t) == sizeof(rbm_task_info_t)),
               "task_info types");
// 音楽の口（ABI 4.4）: sgx_music_info_t は music_info_t と同じ並び
_Static_assert(
    (((sizeof(sgx_music_info_t) == sizeof(music_info_t)) &&
      (offsetof(sgx_music_info_t, error) == offsetof(music_info_t, error))) &&
     (offsetof(sgx_music_info_t, pos_ms) == offsetof(music_info_t, pos_ms))),
    "music info");
_Static_assert((((SGX_MUSIC_LOOP == MUSIC_F_LOOP) &&
                 ((int)SGX_MUSIC_ERROR == (int)MUSIC_ERROR)) &&
                ((int)SGX_MUSIC_FMT_VGM == (int)MUSIC_FMT_VGM)),
               "music enums");
_Static_assert(((sizeof(sgx_mouse_t) == sizeof(rbm_mouse_t)) &&
                (sizeof(sgx_tablet_t) == sizeof(rbm_tablet_t))),
               "input types");
_Static_assert((((sizeof(sgx_adc_stats_t) == sizeof(adcin_stats_t)) &&
                 (offsetof(sgx_adc_stats_t, peak) ==
                  offsetof(adcin_stats_t, peak))) &&
                (offsetof(sgx_adc_stats_t, dc) == offsetof(adcin_stats_t, dc))),
               "adc stats");
_Static_assert(((sizeof(sgx_pad_t) == sizeof(rbm_pad_t)) &&
                (sizeof(sgx_storage_t) == sizeof(rbm_msc_t))),
               "pad / storage types");
_Static_assert((sizeof(sgx_stat_t) == sizeof(rbfs_st_t)), "stat type");
_Static_assert(((((int)SGX_EINVAL == (int)RBFS_EINVAL) &&
                 ((int)SGX_ENODEV == (int)RBFS_ENODEV)) &&
                ((int)SGX_ENOTSUP == (int)RBFS_ENOTSUP)),
               "error codes");
_Static_assert(((((((((int)SGX_WAVE_ORGAN == (int)AUDIO_WAVE_ORGAN) &&
                     ((int)SGX_WAVE_NOISE == (int)AUDIO_WAVE_NOISE)) &&
                    ((int)SGX_SND_NOISE == (int)SND_MODE_NOISE)) &&
                   (SGX_T_DW == TATTR_DW)) &&
                  (SGX_T_ROT270 == TATTR_ROT270)) &&
                 (SGX_T_LEFT_LINE == TATTR_LEFT_LINE)) &&
                (SGX_T_RIGHT_LINE == TATTR_RIGHT_LINE)),
               "constants");
_Static_assert(((int)SGX_MODE_TEXT_BM8 == (int)SCREEN_TEXT_BM8),
               "screen modes");
_Static_assert((((int)SGX_MODE_TEXT_LR_M7 == (int)SCREEN_TEXT_LR_M7) &&
                ((int)SGX_MODE_LR_M7 == (int)SCREEN_LR_M7)),
               "M7 screen modes");

#define MAX_PROGS 8u
#define MAX_TASKS 24u
#define MAX_BLOCKS 48u
#define MAX_RA 8u
#define MAX_OBJS                                                               \
    256u // 同期の部品（mutex・sem・queue）の数（2026-11-06 に 32 -> 256、ユーザー指示: POSIX で動いていたものは
         // 部品を気前よく使う。POV-Ray は起動だけで 30 個余り）
#define SLAB_SLOT                                                              \
    32u // 小さな部品（mutex・sem）は 32 個ずつの塊（1KB、SRAM）から切り分ける。アリーナの区画（MAX_SEG）を食わないように
#define SLAB_SLOTS 32u
#define SLAB_MAX (MAX_OBJS / SLAB_SLOTS)
#define MAX_SHARES 16u
#define MAX_SOCKETS 8u // SGX の Socket / TLS（ABI 1.7）
#define PCM_CH_MAX 8u
#define PCM_FRAMES 128u
#define BASE_PRIO                                                              \
    20u // Ruby と同じ（アプリ 16・音楽 17・音楽先読み 18 より低い。2026-11-24）
// SGX のタスクの優先度 = BASE_PRIO + 2 x prio（上限 30 = アイドルの 1 つ上）。2026-11-20 に段の間を 1 つずつ空けた（それまでは 9 + prio）。
// prio 1 = 20（先読みと同じ。以前の 10 と同じ関係）、prio 2 = 22、prio 3 = 24（シェルのパイプ・背景）、prio 6 以上 = 30
// シェルの子の同じ優先度どうしで回すタイムスライス（µs、2026-12-13）
#define SGX_CHILD_SLICE_US 10000u
#define SGX_PRIO(p) (BASE_PRIO + 2u * (p) > 30u ? 30u : BASE_PRIO + 2u * (p))
#define STOP_SLICE_US 20000u // 待つ関数は、この間隔で止める頼みを見る

static void *cached(void *p) {
    return (
        (p ? (void *)(((uintptr_t)p - PSRAM_NOCACHE_BASE) + PSRAM_CACHED_BASE)
           : NULL));
}
static void *uncached(void *p) {
    return (
        (p ? (void *)(((uintptr_t)p - PSRAM_CACHED_BASE) + PSRAM_NOCACHE_BASE)
           : NULL));
}
static uintptr_t xoff(const void *c) {
    return (((uintptr_t)c - XIP_BASE));
}
static uint32_t lines(uint32_t n) {
    return ((((n + XIP_CACHE_LINE_SIZE) - 1u) &
             (~(uint32_t)(XIP_CACHE_LINE_SIZE - 1u))));
}
static void flush(const void *c, uint32_t n) {
    xip_cache_clean_range(xoff(c), lines(n));
    xip_cache_invalidate_range(xoff(c), lines(n));
}

// ---- 状態 ----
// プログラム（PSRAM）: 像・取ったメモリ・開いたファイル・引数。タスク（SRAM。M33BEATOS の制御の塊とスタックの戻り先）
typedef struct {
    void *p;
    uint32_t bytes;
    bool psram;
} blk_t;
struct sgx_file {
    rbfs_ra_t ra;
    bool used;
};
typedef struct sgx_prog {
    bool used;
    int id;
    uint8_t *mem; // 像と .bss（pmem、キャッシュを通らない窓の番地）
    uint32_t mem_bytes;
    uint8_t *base; // 置いた番地（キャッシュの窓）
    uint32_t flags, stack;
    uint16_t abi_major,
        abi_minor; // 読み込んだ像の ABI 版（2026-11-29、5.22 の構造体末尾拡張の後方互換用）
    char path[200], dir[200];
    char **argv; // 並びと字を 1 つの塊で取る（prog_args_new。2026-12-19）
    int argc;
    blk_t blk[MAX_BLOCKS];
    bool blk_warned; // 上限に当たった知らせを出した
    struct sgx_file *ra; // MAX_RA 個（PSRAM）
    volatile bool stop_req;
    volatile bool suspended; // シェルからの一時停止（MB_SIGSTOP。2026-11-24）
    sgx_entry_t
        builtin; // ファームに組み込んだプログラム（sgbasic、2026-10-31）の入口。NULL なら読み込んだ像の見出しの入口
    volatile bool
        done; // 入口のタスクが終わった（ほかのタスクも終わったら後片づけ）
    bool cleaned;
    bool
        keep; // シェル sgsh の子: 終わっても項番を残し、sgx_prog_release で返す
    int code;
    rbterm_sink_t sink;
    bool
        has_sink; // シェルの子の行き先（背景・パイプの段。入口のタスクが結ぶ。2026-11-06）
    struct sgx_ovl_fw *
        ovl; // オーバーレイ（ABI 4.1。初めて ovl_open したときに PSRAM に取る）
} sgx_prog_t;
struct sgx_task {
    mb_task_t tcb;
    jmp_buf jb; // 止める・終わるときの戻り先
    sgx_prog_t *prog;
    void (*fn)(void *);
    void *arg;
    uint8_t *stack; // SRAM ならそのまま、PSRAM ならキャッシュの窓
    uint32_t stack_bytes;
    bool stack_sram, is_main;
    bool on_core0; // 5.19: Core 0 サブタスクか
    c0task_t *c0;  // on_core0 == true のときの Core 0 タスクスロット
    volatile bool done;
    char name[12];
    char *
        tr; // translate の返す受け場（TR_BYTES、PSRAM。初めて使うときに取る。タスクごと。2026-11-06:
    // 1 つの静的な受け場を、同時に走るプログラムで取り合っていた。この構造は SRAM なので中に持たない）
};
enum { OBJ_MUTEX = 1, OBJ_SEM, OBJ_QUEUE };
struct sgx_mutex {
    mb_mutex_t m;
};
struct sgx_sem {
    mb_sem_t s;
};
struct sgx_queue {
    mb_queue_t q;
    uint8_t *buf;
};
_Static_assert(((sizeof(struct sgx_mutex) <= 32u) &&
                (sizeof(struct sgx_sem) <= 32u)),
               "mutex / sem fit a 32-byte slab slot (SLAB_SLOT)");
struct sgx_socket {
    netsock_t *tcp;
    tlsclient_t *tls;
    sgx_prog_t *owner;
    bool used;
}; // どちらか一方だけ（TLS は TCP を持つ）
typedef struct {
    uint8_t kind;
    bool slab;
    void *p;
    sgx_prog_t *owner;
} obj_t;
typedef struct {
    const uint8_t *data;
    uint32_t count, pos_q16, step_q16;
    uint16_t vol_l, vol_r;
    uint8_t format;
    volatile bool on;
} pcm_ch_t;
typedef struct {
    bool active;
    uint32_t flags; // 入口のプログラム（番号 0）の印
    sgx_prog_t prog[MAX_PROGS];
    struct sgx_task *task[MAX_TASKS];
    obj_t obj[MAX_OBJS];
    uint8_t *slab
        [SLAB_MAX]; // 小さな部品の塊（SRAM、要るときに取り、空になったら返す）
    uint32_t slab_used[SLAB_MAX];         // 塊の中の使っている印（bit = 枠）
    struct sgx_socket *sock[MAX_SOCKETS]; // ABI 1.7 の Socket / TLS
    volatile uint32_t
        net_busy; // いま Socket の待ちの中（この間は LAN のタスクを動かす）
    char sock_err[128]; // 最後の open の理由
    struct {
        char name[16];
        void *p;
    } share[MAX_SHARES];
    uint8_t *back; // 2 枚の面の後ろ（SRAM）。プログラムの全部で 1 つ
    bool
        back_psram; // back が PSRAM の窓か（SRAM が取れなかったとき。2026-10-29）
    volatile bool present_req;
    volatile bool
        page_flip_req; // ABI 4.10: モード 7 の表裏を入れ替える（アプリ時間）
    bool fb_lent;
    uint8_t
        fb_spare; // fb_lend_spare で貸しているページの印（bit = ページ。ABI 4.0）
    const struct sgx_prog
        *fb_lent_to; // 借りたプログラム（終わったら返す。監査 M2-13: 子が借りたまま終わると、親が終わるまで返らなかった）
    bool pcm_open;
    unsigned pcm_rate, pcm_n, pcm_port;
    pcm_ch_t pcm[PCM_CH_MAX];
    // SGX ABI 4.2: voice ごとのストリーム（所有者は stream_owner[]）
    bool stream_open[AUDIO_MAX_VOICES];
    bool stream_req_open[AUDIO_MAX_VOICES];
    bool stream_req_close[AUDIO_MAX_VOICES];
    unsigned stream_rate[AUDIO_MAX_VOICES];
    int stream_err[AUDIO_MAX_VOICES];
} sgx_state_t;
static sgx_state_t *S;
static sgx_prog_t *stream_owner
    [AUDIO_MAX_VOICES];      // ストリームを開いているプログラム（NULL = 空き）
static const sgx_api_t api;  // 表（下で中身を定める）
static mb_mutex_t term_lock; // 端末に書く（いくつものタスクから）
static bool full_text; // 入口のプログラムが SGX_F_FULL_TEXT を使う（30 行）

bool sgx_active(void) {
    return ((S && S->active));
}
uint32_t sgx_flags(void) {
    return ((S ? S->flags : 0u));
}
bool sgx_full_text(void) {
    return full_text;
}
bool sgx_net_active(void) {
    if ((!S))
        return false;
    if (S->net_busy)
        return true;
    for (unsigned i = 0; (i < MAX_SOCKETS); (i++))
        if (S->sock[i])
            return true;
    return false;
}

static struct sgx_task *cur_task(void) {
    if ((!S))
        return NULL;
    if ((get_core_num() == 0u))
        return (struct sgx_task *)c0task_current_user();
    const mb_task_t *self = mb_self();
    for (unsigned i = 0; (i < MAX_TASKS); (i++))
        if (((S->task[i] && (!S->task[i]->on_core0)) &&
             ((&S->task[i]->tcb) == self)))
            return S->task[i];
    return NULL;
}
// 表計算のマクロ（5.10）: コールバックの間は、言語のタスク（Ruby・Python のタスク、BASIC の子のプログラム）の取ったメモリを
// 呼び手（SGCALC）の持ち物にする。子のプログラムの持ち物にすると、子の後片づけでシートのセルが返されてしまう
static struct {
    volatile bool active, in_cb;
    const sgx_macro_sheet_t *sh;
    struct sgx_prog *owner;
    int child;       // BASIC の子のプログラムの番号（-1 = なし）
    const char *src; // ソース（0 終端の写し。PSRAM）
    char *err;
    uint32_t errn, errlen; // 誤りの文（stderr に出たもの）
    char last[200];
    uint32_t lastlen; // stdout の最後の行（誤りの文が無いときに使う）
    bool line_done;
} MC = {.child = -1};
static sgx_prog_t *cur_prog(void) {
    struct sgx_task *t = cur_task();
    if (((MC.in_cb && MC.owner) && ((!t) || (t->prog->id == MC.child))))
        return MC.owner;
    return ((t ? t->prog : (&S->prog[0])));
}

// ---- 誤りで止まったタスク（2026-11-07、ユーザー指示: スタックがあふれたときはそのプログラムだけを終わらせる）----
// RTOS の UsageFault（STKOF など）が mb_fault_resume_pc を聞き、ここが返す sgx_fault_exit からタスクとして続ける（スタックの下限の
// 少し上に作り直した枠の上）。プログラムを止める頼みを立てて終わりの番号を 139 にし、タスクの頭（setjmp）へ戻る。そこから先は
// ふつうの終わりと同じ（持ったミューテックスを手放す・ストアを閉じる・ほかのタスクも止まる）
static void sgx_fault_exit(uint32_t cfsr) {
    struct sgx_task *t = cur_task();
    if ((!t)) {
        for (;;)
            (void)mb_sleep_us(1000000);
    }
    const bool stkof = (((cfsr & (1u << 20)) != 0)); // UFSR.STKOF
    printf(
        "[sgx] %s (task %s): %s (cfsr %08lx) -- ending the program\n",
        // cppcheck-suppress nullPointerRedundantCheck ; !t は永久に眠る（道具は先へ進むと考える）
        t->prog->path, t->name, (stkof ? "stack overflow" : "fault"),
        (unsigned long)cfsr);
    char b[96];
    snprintf(b, sizeof b, "\n[%s in task %s: the program was ended]\n",
             (stkof ? "stack overflow" : "fault"), t->name);
    rbterm_puts(b);
    t->prog->code = 139;
    t->prog->stop_req = true;
    longjmp(t->jb, 2);
}
// cppcheck-suppress constParameterPointer   // 引数の型は RTOS の宣言（m33beatos.h）が決める
uintptr_t mb_fault_resume_pc(mb_task_t *mt, uint32_t cfsr) {
    (void)cfsr;
    if ((!S))
        return 0;
    for (unsigned i = 0; (i < MAX_TASKS); (i++))
        if (((S->task[i] && ((&S->task[i]->tcb) == mt)) && (!S->task[i]->done)))
            return (uintptr_t)sgx_fault_exit;
    return 0; // SGX のタスクでなければ今までどおり止まる
}
#define P (cur_prog())

int sgx_current_program_id(void) {
    struct sgx_task *t = cur_task();
    return ((t ? t->prog->id : -1));
}

// 止める頼み（ESC・program_stop・exit）を見る。来ていれば、そのタスクの入口の手前へ戻る（戻らない）
void sgx_stop_point(void) {
    struct sgx_task *t = cur_task();
    if ((t && (rb_stop_requested() || t->prog->stop_req))) {
        if ((get_core_num() == 0u)) {
            c0task_exit_self();
            return;
        }
        longjmp(t->jb, 1);
    }
}

// ---- 像（再配置）----
bool sgx_is_image(const uint8_t *p, uint32_t n) {
    return (((n >= sizeof(sgx_header_t)) &&
             (((const sgx_header_t *)(const void *)p)->magic == SGX_MAGIC)));
}
// 見出しを確かめる（n = 像と再配置の表の大きさ = ファイルの大きさ）。NULL = よい
// 【2026-11-06、ABI 4.0】4.x と 3.x の両方を受ける（4.0 は表の末尾に足しただけなので、3.x のプログラムはそのまま走る）
// タスクのスタックの上限（2026-12-05、意地悪テスト。頭の stack_size が 0xFFFFFFF0 の .sgx で、
// 確保の大きさの計算があふれてウォッチドッグで再起動した）。いちばん大きい見本でも 256KB
#define SGX_STACK_MAX (4u * 1024u * 1024u)
static const char *check_header(const sgx_header_t *h, uint32_t n) {
    if (((h->magic != SGX_MAGIC) || (h->header_size < sizeof(sgx_header_t))))
        return "not an SGX program";
    if (((h->abi_major != SGX_ABI_MAJOR) &&
         (h->abi_major != SGX_ABI_COMPAT_MAJOR)))
        return "the program needs another ABI version";
    if (((h->abi_major == SGX_ABI_MAJOR) && (h->abi_minor > SGX_ABI_MINOR)))
        return "the program needs a newer firmware (ABI minor)";
    if ((h->link_base != SGX_LINK_BASE))
        return "the program is linked at another address";
    if (((((uint64_t)h->image_size + ((uint64_t)h->reloc_count * 4u)) != n) ||
         (((uint64_t)h->image_size + h->bss_size) > SGX_LOAD_MAX)))
        return "bad image size";
    if ((((h->entry < sizeof *h) || (h->entry >= h->image_size)) ||
         (!(h->entry & 1u))))
        return "bad entry";
    if ((h->stack_size > SGX_STACK_MAX))
        return "bad stack size";
    return NULL;
}
// 像の置き場を取る（像・表・.bss のうち大きいほう）
// 高位側から優先確保し、FB 解放時に 0x15000000 から 1 枚の大きな連続空き領域ができるようにする（2026-11-24）
static const char *place_image(sgx_prog_t *g, const sgx_header_t *h,
                               uint32_t n) {
    const uint32_t need =
        ((((h->image_size + h->bss_size) > n) ? (h->image_size + h->bss_size)
                                              : n));
    usb_lock();
    g->mem = pmem_alloc(need, 32, VMEM_HEAP_HIGH, "sgx program");
    if ((!g->mem))
        g->mem = pmem_alloc(need, 32, VMEM_PLANE, "sgx program");
    usb_unlock();
    if ((!g->mem))
        return "not enough PSRAM for the program";
    g->mem_bytes = need;
    g->base = cached(g->mem);
    xip_cache_invalidate_range(xoff(g->base), lines(need));
    return NULL;
}
static const char *fixup_image(sgx_prog_t *g, const sgx_header_t *h0);
// img（n バイト、どこでもよい）を pmem に置いて番地を直す。NULL = できた
static const char *load_image(sgx_prog_t *g, const uint8_t *img, uint32_t n) {
    sgx_header_t h;
    if ((n < sizeof h))
        return "not an SGX program";
    memcpy((&h), img, sizeof h);
    const char *e = check_header((&h), n);
    if ((!e))
        e = place_image(g, (&h), n);
    if (e)
        return e;
    memcpy(g->mem, img, n); // キャッシュを通らない窓で書く
    return fixup_image(g, (&h));
}
// ファイルから直に置き場へ読む（2026-11-06、ABI 4.0 の実装）。ファイルを丸ごと別に読んでから写すと、
// 像の 2 倍の PSRAM が要り（2MB の像で 4MB）、ファイラーの読み込みの上限（1MB）にもかかった
static const char *load_image_file(sgx_prog_t *g, const char *abs) {
    rbfs_ra_t *ra = NULL;
    usb_lock();
    ra = pmem_alloc(sizeof *ra, 8, VMEM_HEAP_HIGH, "sgx load");
    usb_unlock();
    if ((!ra))
        return "no PSRAM";
    const char *e = NULL;
    sgx_header_t h;
    if (rbfs_ra_open_psram(abs, ra))
        e = "could not open the file";
    else if ((ra->size < sizeof h))
        e = "not an SGX program";
    else if (rbfs_ra_read(ra, 0, (uint8_t *)(&h), sizeof h))
        e = "could not read the file";
    if ((!e))
        e = check_header((&h), ra->size);
    if ((!e))
        e = place_image(g, (&h), ra->size);
    if (((!e) && rbfs_ra_read(ra, 0, g->mem, ra->size)))
        e = "could not read the file";
    if (ra->open)
        rbfs_ra_close(ra);
    usb_lock();
    pmem_free(ra);
    usb_unlock();
    return ((e ? e : fixup_image(g, (&h))));
}
// 置いた像の番地を直し、.bss を 0 にする
static const char *fixup_image(sgx_prog_t *g, const sgx_header_t *h0) {
    const sgx_header_t h = (*h0);
    const uint32_t need = g->mem_bytes;
    const uint32_t delta = (((uint32_t)(uintptr_t)g->base - h.link_base));
    const uint32_t *rel =
        (const uint32_t *)(const void *)(g->mem + h.image_size);
    for (uint32_t i = 0; (i < h.reloc_count); (i++)) {
        const uint32_t off = rel[i];
        if ((((off > h.image_size) || ((h.image_size - off) < 4u)) ||
             (off & 3u)))
            return "bad relocation";
        uint32_t *w = (uint32_t *)(void *)(g->mem + off);
        *w += delta;
    }
    memset((g->mem + h.image_size), 0,
           (need - h.image_size)); // .bss（表の所も）
    xip_cache_invalidate_range(xoff(g->base), lines(need));
    g->flags = h.flags;
    g->stack = ((h.stack_size ? h.stack_size : (16u * 1024u)));
    g->abi_major = h.abi_major;
    g->abi_minor = h.abi_minor;
    return NULL;
}

// ---- タスク ----
static void task_entry(void *arg) {
    struct sgx_task *t = arg;
    if ((t->is_main &&
         t->prog
             ->has_sink)) // 背景・パイプの段の行き先（2026-11-06。以前は予約を先着順で取った）
        rbterm_bind_task(mb_self(), t->prog->sink.out, t->prog->sink.in,
                         t->prog->sink.user);
    const int why = setjmp(t->jb);
    if ((!why)) {
        if (t->is_main) {
            sgx_entry_t entry = t->prog->builtin;
            if ((!entry)) {
                const sgx_header_t *h =
                    (const sgx_header_t *)(const void *)t->prog->base;
                entry = (sgx_entry_t)(uintptr_t)h->entry;
            }
            t->prog->code = entry((&api), t->prog->argc, t->prog->argv);
        } else
            t->fn(t->arg);
    } else if ((((why == 1) && t->is_main) && (!t->prog->stop_req))) {
        rbterm_puts("\n[stopped]\n");
    }
    // 持ったままのミューテックスを手放す（2026-11-06）。exit・止める頼み・受け取られない C++ の例外で、ロックの中から抜けることがある
    // （POV-Ray の bad_alloc）。持ったままタスクが終わると M33BEATOS が panic して本体ごと再起動していた
    for (unsigned n = 0; (mb_self()->owned && (n < 64u)); (n++)) {
        mb_mutex_t *m = mb_self()->owned;
        m->count = 1;
        (void)mb_mutex_unlock(m);
        printf("[sgx] task %s ended holding mutex %s: released\n",
               (mb_self()->name ? mb_self()->name : "?"),
               (m->name ? m->name : "?"));
    }
    if (t->is_main) {
        sgx_store_close_owner(
            t->prog
                ->id); // ブロックストアを書き戻して閉じる（ABI 4.0。止められた・殺されたときは後片づけで捨てる）
        rbterm_unbind_task(mb_self());
    }
    t->done = true;
    if (t->is_main) {
        t->prog->stop_req = true;
        t->prog->done = true;
    } // 入口が終わった: そのプログラムのほかのタスクも止める
}
static struct sgx_task *task_new(sgx_prog_t *g, void (*fn)(void *), void *arg,
                                 uint32_t stack, unsigned prio, bool sram,
                                 const char *name, bool is_main) {
    unsigned slot = MAX_TASKS;
    for (unsigned i = 0; (i < MAX_TASKS); (i++))
        if ((!S->task[i])) {
            slot = i;
            break;
        }
    if ((slot == MAX_TASKS))
        return NULL;
    if ((stack > SGX_STACK_MAX))
        return NULL; // 巨大なスタック（壊れた頭・API の誤用）は作らない（2026-12-05）
    if ((stack < 1024u))
        stack =
            1024u; // 最小 1KB（2026-11-20、ユーザー指示: 小さなタスク向け。以前は 2KB。
    // 例外の入口の退避（浮動小数点込みで約 200 B）を引いても数百 B が使える。cpubench の計算のタスクは最大 604 B）
    usb_lock();
    // 管理表の置き場（2026-11-28）: スタックを SRAM に取るときは、スタックを下から取ってから管理表をそのすぐ隣（下から）に取る。
    // 前は管理表をいつも上の端から取っていて、上の端を字の行（テキスト面、字を書くたびに上の端から取って返す）と取り合い、
    // 字の行が返ったあと空きの真ん中に 340 B が残って最大の塊を割った（cpubench のモード 5 で 72KB -> 66KB、倍精度の SRAM 版が測れない）。
    // スタックが PSRAM のときは今までどおり上の端から（下の大きな空きを区切らない）
    uint8_t *sstack =
        ((sram ? vmem_alloc(stack, 8, VMEM_PLANE, "sgx stack") : NULL));
    struct sgx_task *t = vmem_alloc(
        sizeof *t, 8, (sstack ? VMEM_PLANE : VMEM_PLANE_HIGH), "sgx task");
    if (((!t) && sstack))
        vmem_free(sstack);
    if (t) {
        memset(t, 0, sizeof *t);
        if (sstack) {
            t->stack = sstack;
            t->stack_sram = true;
        }
        if ((!t->stack)) {
            uint8_t *u = pmem_alloc(stack, 8, VMEM_HEAP_HIGH, "sgx stack");
            if (u) {
                t->stack = cached(u);
                xip_cache_invalidate_range(xoff(t->stack), lines(stack));
            }
        }
        if ((!t->stack)) {
            vmem_free(t);
            t = NULL;
        }
    }
    usb_unlock();
    if ((!t))
        return NULL;
    t->prog = g;
    t->fn = fn;
    t->arg = arg;
    t->stack_bytes = stack;
    t->is_main = is_main;
    snprintf(t->name, sizeof t->name, "%s", (name ? name : "sgx"));
    S->task[slot] = t;
    if ((mb_task_create((&t->tcb), t->name, task_entry, t, t->stack, stack,
                        SGX_PRIO(((prio > 20u) ? 20u : prio))) != MB_OK)) {
        S->task[slot] = NULL;
        // 置き場は reap が返さないので、ここで返す（【訂正 2026-11-27】注釈どおりに返していなかった。"sgx task" とスタックが残った）
        usb_lock();
        if (t->stack_sram)
            vmem_free(t->stack);
        else {
            xip_cache_clean_range(xoff(t->stack), lines(t->stack_bytes));
            pmem_free(uncached(t->stack));
        }
        vmem_free(t);
        usb_unlock();
        return NULL;
    }
    // シェルから起こしたもの（子のプログラムのタスクすべてと、シェルが作る
    // パイプの段）は、同じ優先度どうしでタイムスライスを回す（2026-12-13）。
    // 背景で CPU を使い切る子がいると、後から起こした同じ優先度の子が一度も
    // 走れず、シェルが戻らなかった
    if ((g->keep || (((!is_main) && g->builtin) && (prio >= 1u))))
        mb_task_set_slice_us((&t->tcb), SGX_CHILD_SLICE_US);
    return t;
}
static struct sgx_task *task_new_core0(sgx_prog_t *g, void (*fn)(void *),
                                       void *arg, uint32_t stack, bool sram,
                                       const char *name) {
    unsigned slot = MAX_TASKS;
    for (unsigned i = 0; (i < MAX_TASKS); (i++))
        if ((!S->task[i])) {
            slot = i;
            break;
        }
    if ((slot == MAX_TASKS))
        return NULL;
    if ((stack > SGX_STACK_MAX))
        return NULL;
    if ((stack < 1024u))
        stack = 1024u;
    usb_lock();
    // 置き場の取り方は task_new と同じ（2026-11-28: スタックが SRAM なら管理表もその隣に下から）
    uint8_t *sstack =
        ((sram ? vmem_alloc(stack, 8, VMEM_PLANE, "sgx c0stack") : NULL));
    struct sgx_task *t = vmem_alloc(
        sizeof *t, 8, (sstack ? VMEM_PLANE : VMEM_PLANE_HIGH), "sgx c0task");
    if (((!t) && sstack))
        vmem_free(sstack);
    if (t) {
        memset(t, 0, sizeof *t);
        if (sstack) {
            t->stack = sstack;
            t->stack_sram = true;
        }
        if ((!t->stack)) {
            uint8_t *u = pmem_alloc(stack, 8, VMEM_HEAP_HIGH, "sgx c0stack");
            if (u) {
                t->stack = cached(u);
                xip_cache_invalidate_range(xoff(t->stack), lines(stack));
            }
        }
        if ((!t->stack)) {
            vmem_free(t);
            t = NULL;
        }
    }
    usb_unlock();
    if ((!t))
        return NULL;
    t->prog = g;
    t->fn = fn;
    t->arg = arg;
    t->stack_bytes = stack;
    t->on_core0 = true;
    snprintf(t->name, sizeof t->name, "%s", (name ? name : "c0"));
    // 先に Core 0 タスクを起動して t->c0 を確定してから S->task[slot] に公開する
    // （先に公開すると、c0task_create 中にアプリのタスクの reap() が t->c0==NULL を終了扱いして誤解放する）
    t->c0 = c0task_create(fn, arg, t, t->stack, stack, t->name);
    if ((!t->c0)) {
        usb_lock();
        if (t->stack_sram)
            vmem_free(t->stack);
        else {
            xip_cache_clean_range(xoff(t->stack), lines(t->stack_bytes));
            pmem_free(uncached(t->stack));
        }
        vmem_free(t);
        usb_unlock();
        return NULL;
    }
    __dmb();
    S->task[slot] = t;
    return t;
}
static void task_free(unsigned i) {
    struct sgx_task *t = S->task[i];
    S->task[i] = NULL;
    if ((t->on_core0 && t->c0)) {
        c0task_destroy(t->c0);
        t->c0 = NULL;
    }
    usb_lock();
    if (t->stack_sram)
        vmem_free(t->stack);
    else {
        xip_cache_clean_range(xoff(t->stack), lines(t->stack_bytes));
        pmem_free(uncached(t->stack));
    }
    if (t->tr)
        pmem_free(t->tr);
    vmem_free(t);
    usb_unlock();
}

// ---- メモリ（取ったものは覚えておき、終わったら返す）----
static void *track(void *p, uint32_t bytes, bool psram) {
    if ((!p))
        return NULL;
    sgx_prog_t *g = P;
    for (unsigned i = 0; (i < MAX_BLOCKS); (i++))
        if ((!g->blk[i].p)) {
            g->blk[i] = (blk_t){p, bytes, psram};
            return p;
        }
    psram ? pmem_free(p) : vmem_free(p);
    // 黙って NULL を返すと気づけない（awk・sed などが途中から壊れた。2026-12-18）。1 本につき 1 度だけ出す
    if ((!g->blk_warned)) {
        g->blk_warned = true;
        printf("[sgx] ** program %d holds %u blocks, the limit: use malloc "
               "for small ones **\n",
               g->id, (unsigned)MAX_BLOCKS);
    }
    return NULL;
}
// アリーナはアプリのタスクもアプリ時間に触る。アプリはアプリ時間に usb_lock を持っているので、その中で
static void *a_psram_alloc(uint32_t bytes, uint32_t align) {
    if ((get_core_num() == 0u))
        return NULL;
    // シェル（sgsh、prog[0]）のヒープは高位側から取る（FB 解放後に低位先頭から連続大空きを残すため。2026-11-24）
    const vmem_life_t life =
        ((((P->id == 0) && rb_shell_running()) ? VMEM_HEAP_HIGH : VMEM_PLANE));
    usb_lock();
    void *p = track(
        pmem_alloc(bytes, ((align < 32u) ? 32u : align), life, "sgx block"),
        bytes, true);
    usb_unlock();
    if ((!p))
        return NULL;
    xip_cache_invalidate_range(xoff(cached(p)), lines(bytes));
    return cached(p);
}
static void give(sgx_prog_t *g, unsigned i) {
    blk_t *b = (&g->blk[i]);
    if (b->psram) {
        flush(cached(b->p), b->bytes);
        pmem_free(b->p);
    } else
        vmem_free(b->p);
    b->p = NULL;
}
static void a_psram_free(void *c) {
    if (((!c) || (get_core_num() == 0u)))
        return;
    const void *u = uncached(c);
    usb_lock();
    sgx_prog_t *g = P;
    for (unsigned i = 0; (i < MAX_BLOCKS); (i++))
        if (((g->blk[i].p == u) && g->blk[i].psram)) {
            give(g, i);
            break;
        }
    usb_unlock();
}
static uint32_t a_psram_largest(void) {
    return (uint32_t)pmem_free_largest();
}
static void *a_sram_alloc(uint32_t bytes, uint32_t align) {
    if ((get_core_num() == 0u))
        return NULL;
    usb_lock();
    // 小さな常駐ブロック（sgx_sram_locks 32B など）が .music_ovl の直後に刺さって大きな連続空きを割らないよう、上端から取る（2026-11-24）
    const vmem_life_t life = (((bytes <= 256u) ? VMEM_PLANE_HIGH : VMEM_PLANE));
    void *p =
        track(vmem_alloc(bytes, ((align < 4u) ? 4u : align), life, "sgx sram"),
              bytes, false);
    usb_unlock();
    return p;
}
static void a_sram_free(void *p) {
    if (((!p) || (get_core_num() == 0u)))
        return;
    usb_lock();
    sgx_prog_t *g = P;
    for (unsigned i = 0; (i < MAX_BLOCKS); (i++))
        if (((g->blk[i].p == p) && (!g->blk[i].psram))) {
            give(g, i);
            break;
        }
    usb_unlock();
}
static uint32_t a_sram_largest(void) {
    return (uint32_t)vmem_free_largest();
}

// FB のページを貸す（画面モードが FB を使わない間だけ。返すときは書き戻して黒で消す）
// 走っているプログラムが FB のページを借りている（2026-11-17、src/archive/arcfw.c が FB を作業場に借りる前に見る）
bool sgx_fb_borrowed(void) {
    return ((S && (S->fb_lent || S->fb_spare)));
}
static unsigned a_fb_borrow(void **pages, unsigned max, uint32_t *page_bytes) {
    const int m = rbm_mode();
    if (((((m == SGX_MODE_TEXT_FB) || (m == SGX_MODE_TEXT_LR_C8)) ||
          (m == SGX_MODE_TEXT_LR_C4)) ||
         vga_fb_visible()))
        return 0;
    unsigned n = 0;
    const uint32_t pb = (uint32_t)app_fb_page_bytes();
    for (unsigned i = 0; ((i < app_fb_pages()) && (n < max)); (i++)) {
        void *u = app_fb_page(i);
        if ((!u))
            continue;
        xip_cache_invalidate_range(xoff(cached(u)), pb);
        pages[(n++)] = cached(u);
    }
    if (page_bytes)
        *page_bytes = pb;
    S->fb_lent = ((n > 0));
    if (S->fb_lent)
        S->fb_lent_to = cur_prog();
    return n;
}
static void a_fb_return(void) {
    if (((!S->fb_lent) && (!S->fb_spare)))
        return;
    const uint32_t pb = (uint32_t)app_fb_page_bytes();
    for (unsigned i = 0; (i < app_fb_pages()); (i++)) {
        void *u = app_fb_page(i);
        if (((!u) || ((!S->fb_lent) && (!(S->fb_spare & (1u << i))))))
            continue;
        flush(cached(u), pb);
        memset(u, 0, pb);
    }
    S->fb_lent = false;
    S->fb_spare = 0;
    S->fb_lent_to = NULL;
}
// FB を表示しているモードで、keep の 1 ページ（表示と書き込みに使う）を残して残りのページを貸す（2026-11-06、ABI 4.0。
// POV-Ray のように 1 ページだけ表示して PSRAM を多く使うプログラムのため）。表示・書き込みのページは keep にする。
// 貸している間は、貸したページへの切り替え・fb_page・blit の元・画面モードの切り替えを断る（ファームがそこへ描かないように）。
// 返すのは fb_return（黒で消す）か、プログラムの終わり
static unsigned a_fb_lend_spare(int keep, void **pages, unsigned max,
                                uint32_t *page_bytes) {
    const int m = rbm_mode();
    // モード 7（ビットマップ、FB を出さない）でも貸す（2026-11-07、ABI 4.3。POV-Ray は描いている間モード 7 に縮めて出し、keep のページへ書く）
    if (((((m != SGX_MODE_TEXT_FB) && (m != SGX_MODE_TEXT_LR_C8)) &&
          (m != SGX_MODE_TEXT_LR_C4)) &&
         (m != SGX_MODE_TEXT_BM8)))
        return 0;
    if ((((S->fb_lent || S->fb_spare) || (keep < 0)) || (keep >= rbm_pages())))
        return 0;
    rbm_set_disp_page(keep);
    rbm_set_write_page(keep);
    unsigned n = 0;
    const uint32_t pb = (uint32_t)app_fb_page_bytes();
    for (unsigned i = 0; ((i < app_fb_pages()) && (n < max)); (i++)) {
        void *u = app_fb_page(i);
        if (((!u) || ((int)i == keep)))
            continue;
        xip_cache_invalidate_range(xoff(cached(u)), pb);
        pages[(n++)] = cached(u);
        S->fb_spare |= (uint8_t)(1u << i);
    }
    if (S->fb_spare)
        S->fb_lent_to = cur_prog();
    // 番地の小さい順に並べる（2026-11-06、ABI 4.1。FB のページは上の端から取ってあるので、ページの番号の順だと番地が下がっていく。
    // 続いたページをまとめて 1 つの作業場に使いたいプログラム（povray の PNG の作業場）のため）
    for (unsigned a = 1; (a < n); (a++))
        for (unsigned b = a;
             ((b > 0) && ((uintptr_t)pages[(b - 1)] > (uintptr_t)pages[b]));
             (b--)) {
            void *t = pages[b];
            pages[b] = pages[(b - 1)];
            pages[(b - 1)] = t;
        }
    if (page_bytes)
        *page_bytes = pb;
    return n;
}
static bool page_lent(int p) {
    return (
        (S->fb_lent || (((p >= 0) && (p < 8)) && (S->fb_spare & (1u << p)))));
}

// ABI 5.18（2026-11-24）: モード 2 FB の動的解放・再確保
static int a_fb_release(void) {
    if ((S->fb_lent || S->fb_spare))
        return -SGX_EBUSY;
    const char *e = rbm_fb_release();
    return ((e ? -SGX_EBUSY : 0));
}
static int a_fb_acquire(unsigned pages) {
    const char *e = rbm_fb_acquire(pages);
    return ((e ? -SGX_ENOMEM : (int)app_fb_pages()));
}
static int a_fb_acquire_ex(unsigned pages, uint32_t page_bytes) {
    const char *e = rbm_fb_acquire_ex(pages, page_bytes);
    return ((e ? -SGX_ENOMEM : (int)app_fb_pages()));
}
// ABI 5.40（2026-12-09）: Shift_JIS（cp932）の 2 バイト文字 -> Unicode
static uint32_t a_sjis_to_ucs(uint8_t lead, uint8_t trail) {
    return sjis_to_ucs(lead, trail);
}

// ---- 実行 ----
// exit: プログラムが終わる（どのタスクから呼んでも）。呼んだタスクはその場で入口の手前へ戻る
static void a_exit(int code) {
    struct sgx_task *t = cur_task();
    if ((!t))
        return;
    t->prog->code = code;
    t->prog->stop_req = true;
    if ((get_core_num() == 0u)) {
        c0task_exit_self();
        return;
    }
    longjmp(t->jb, 2);
}
static bool a_stop_requested(void) {
    struct sgx_task *t = cur_task();
    return ((rb_stop_requested() || (t && t->prog->stop_req)));
}
static void a_sleep_us(uint32_t us) { // 長い眠りも、止める頼みを見ながら
    if ((get_core_num() == 0u)) {
        for (;;) {
            sgx_stop_point();
            const uint32_t n = (((us > STOP_SLICE_US) ? STOP_SLICE_US : us));
            c0task_sleep_us((n ? n : 1u));
            if ((us <= STOP_SLICE_US))
                break;
            us -= STOP_SLICE_US;
        }
        return;
    }
    for (;;) {
        sgx_stop_point();
        const uint32_t n = (((us > STOP_SLICE_US) ? STOP_SLICE_US : us));
        (void)mb_sleep_us((n ? n : 1u));
        if ((us <= STOP_SLICE_US))
            break;
        us -= STOP_SLICE_US;
    }
}
static void a_yield(void) {
    sgx_stop_point();
    if ((get_core_num() == 0u)) {
        c0task_yield();
        return;
    }
    (void)mb_sleep_us(1000);
}
static uint32_t a_ms(void) {
    return rbm_ms();
}
static uint64_t a_us(void) {
    return time_us_64();
}
static uint64_t a_utc_us(void) {
    return rbm_utc_us();
}
static bool a_clock_set(void) {
    return rbm_clock_set();
}
static uint32_t a_seed(void) {
    return rbm_seed();
}
static void a_log(const char *s, unsigned n) {
    for (unsigned i = 0; (i < n); (i++))
        putchar(s[i]);
}
// 浮動小数点の変換は C のとおりに（pico_printf の %g などは形が違う。sgx_fmt.c、2026-12-18）
static int a_vsnprintf(char *b, size_t n, const char *f, va_list ap) {
    return sgx_fmt_vsnprintf(b, n, f, ap);
}
static void a_term_write(const char *s, unsigned n) {
    mb_mutex_lock_always((&term_lock));
    rbterm_write(s, n);
    (void)mb_mutex_unlock((&term_lock));
}
static void a_term_write_err(const char *s, unsigned n) {
    mb_mutex_lock_always((&term_lock));
    rbterm_write_err(s, n);
    (void)mb_mutex_unlock((&term_lock));
} // ABI 3.5
static unsigned a_term_getline(char *b, unsigned max) {
    return rb_stdin_read((unsigned char *)b, max);
}
static const char *a_program_dir(void) {
    return P->dir;
}
static const char *a_program_path(void) {
    return P->path;
}

// ---- 画面 ----
static int a_mode(void) {
    return rbm_mode();
}
static const char *a_set_mode(int m) {
    // 貸している間は、FB を RGB555 のまま使うか使わないモード（0・1・2・7・8・9）にだけ替えてよい（2026-11-07、ABI 4.3）。
    // SGX からの切り替えはテストパターンを描かない（app_fb_keep）ので、貸したページには触らない。モード 3・4 は FB の形が CLUT に変わり、
    // ローレゾ面も開くので、今までどおり断る（ABI 4.0）
    const int base = ((m & 0xFF));
    if (((((((S->fb_spare && (base != SGX_MODE_OFF)) &&
             (base != SGX_MODE_TEXT)) &&
            (base != SGX_MODE_TEXT_FB)) &&
           (base != SGX_MODE_TEXT_BM8)) &&
          (base != SGX_MODE_TEXT_LR_M7)) &&
         (base != SGX_MODE_LR_M7)))
        return "FB pages are lent (fb_return first)";
    return rbm_set_mode(m);
}
static bool a_fb_visible(void) {
    return rbm_fb_visible();
}
static void a_set_fb_visible(bool on) {
    rbm_set_fb_visible(on);
}
static bool a_text_visible(void) {
    return rbm_text_visible();
}
static void a_set_text_visible(bool on) {
    rbm_set_text_visible(on);
}
static void a_wait_frames(unsigned n) {
    rbm_wait_frames(n);
}
static uint32_t a_frame_count(void) {
    return video_frame_count();
}
static void a_video_info(sgx_video_info_t *o) {
    rbm_video_info_t tmp;
    rbm_video_info((&tmp));
    const sgx_prog_t *p = P;
    const bool has_lr_size =
        ((((!p) || p->builtin) ||
          ((p->abi_major == SGX_ABI_MAJOR) && (p->abi_minor >= 22u))));
    memcpy(o, (&tmp),
           (has_lr_size ? sizeof tmp : offsetof(sgx_video_info_t, lr_w)));
}
static void a_core_stat(sgx_core_stat_t *o) {
    rbm_core_stat((rbm_core_stat_t *)(void *)o);
}
static uint16_t a_rgb(unsigned r, unsigned g, unsigned b) {
    return rbm_rgb(r, g, b);
}
static int a_fb_pages(void) {
    return rbm_pages();
}
static int a_disp_page(void) {
    return rbm_disp_page();
}
static void a_set_disp_page(int p) {
    if ((((p >= 0) && (p < rbm_pages())) && (!page_lent(p))))
        rbm_set_disp_page(p);
}
static int a_write_page(void) {
    return rbm_write_page();
}
static void a_set_write_page(int p) {
    if ((((p >= 0) && (p < rbm_pages())) && (!page_lent(p))))
        rbm_set_write_page(p);
}
static void *a_fb_page(int p) {
    return (((((p >= 0) && (p < rbm_pages())) && (!(S->fb_spare & (1u << p))))
                 ? (void *)rbm_page_fb(p)
                 : NULL));
}
static int a_fb_bits(void) {
    return rbm_fb_bits();
}
static void a_fb_palette(int i, uint16_t c) {
    if (((i >= 0) && (i < 256)))
        rbm_fb_palette(i, c);
}
static uint16_t a_fb_palette_get(int i) {
    return ((((i >= 0) && (i < 256)) ? rbm_fb_palette_get(i) : 0u));
}
static inline uint8_t *fb8(void) {
    return (uint8_t *)(void *)rbm_fb();
}
#define DRAW(name, ...)                                                        \
    do {                                                                       \
        if (!rbm_fb())                                                         \
            break;                                                             \
        const int b_ = rbm_fb_bits();                                          \
        if (b_ == 8)                                                           \
            name##8(fb8(), __VA_ARGS__);                                       \
        else if (b_ == 4)                                                      \
            name##4(fb8(), __VA_ARGS__);                                       \
        else                                                                   \
            name(rbm_fb(), __VA_ARGS__);                                       \
    } while (0)
static void a_fb_clear(uint32_t c) {
    DRAW(fill, 0, 0, RBM_W, RBM_H, (int32_t)c);
}
static void a_fb_pset(int x, int y, uint32_t c) {
    DRAW(put, x, y, (int32_t)c);
}
static int32_t a_fb_pget(int x, int y) {
    if ((((!rbm_fb()) || ((uint32_t)x >= (uint32_t)RBM_W)) ||
         ((uint32_t)y >= (uint32_t)RBM_H)))
        return -1;
    const int b = rbm_fb_bits();
    return (((b == 8) ? fb8()[((y * RBM_W) + x)]
                      : ((b == 4) ? get4(fb8(), x, y)
                                  : rbm_fb()[((y * RBM_W) + x)])));
}
static void a_fb_line(int x0, int y0, int x1, int y1, uint32_t c) {
    DRAW(line, x0, y0, x1, y1, (int32_t)c);
}
static void a_fb_rect(int x, int y, int w, int h, uint32_t c) {
    if (((w <= 0) || (h <= 0)))
        return;
    const int32_t x1 = clampc(((x + w) - 1)), y1 = clampc(((y + h) - 1));
    DRAW(hline, x, x1, y, (int32_t)c);
    DRAW(hline, x, x1, y1, (int32_t)c);
    DRAW(vline, x, y, y1, (int32_t)c);
    DRAW(vline, x1, y, y1, (int32_t)c);
}
static void a_fb_fill_rect(int x, int y, int w, int h, uint32_t c) {
    DRAW(fill, x, y, w, h, (int32_t)c);
}
static void a_fb_triangle(int x0, int y0, int x1, int y1, int x2, int y2,
                          uint32_t c) {
    DRAW(tri, x0, y0, x1, y1, x2, y2, (int32_t)c);
}
static void a_fb_fill_triangle(int x0, int y0, int x1, int y1, int x2, int y2,
                               uint32_t c) {
    DRAW(fill_tri, x0, y0, x1, y1, x2, y2, (int32_t)c);
}
static void a_fb_blit(int sp, int sx, int sy, int w, int h, int dx, int dy,
                      int32_t key) {
    if ((!rbm_fb()))
        return;
    if ((sp < 0))
        sp = rbm_write_page();
    if (((sp >= rbm_pages()) || (S->fb_spare & (1u << sp))))
        return;
    uint16_t *src = rbm_page_fb(sp);
    if ((!src))
        return;
    const int bits = rbm_fb_bits();
    if ((bits == 8))
        blit8(fb8(), (const uint8_t *)(const void *)src, sx, sy, w, h, dx, dy,
              ((key > 0xFF) ? -1 : key));
    else if ((bits == 4))
        blit4(fb8(), (const uint8_t *)(const void *)src, sx, sy, w, h, dx, dy,
              ((key > 0xF) ? -1 : key));
    else
        blit(rbm_fb(), src, sx, sy, w, h, dx, dy, ((key > 0xFFFF) ? -1 : key));
}
static bool block_ok(int w, int h) {
    return ((((w > 0) && (h > 0)) &&
             (((int64_t)w * h) <= ((int64_t)RBM_W * RBM_H))));
}
static void a_fb_get_block(int x, int y, int w, int h, void *out) {
    if (((!rbm_fb()) || (!block_ok(w, h))))
        return;
    if ((rbm_fb_bits() == 4))
        get_block4(fb8(), x, y, w, h, out);
    else if ((rbm_fb_bytes() == 1))
        get_block8(fb8(), x, y, w, h, out);
    else
        get_block(rbm_fb(), x, y, w, h, out);
}
static void a_fb_put_block(int x, int y, int w, int h, const void *in,
                           int32_t key) {
    if (((!rbm_fb()) || (!block_ok(w, h))))
        return;
    if ((rbm_fb_bits() == 4))
        put_block4(fb8(), x, y, w, h, in, ((key > 0xF) ? -1 : key));
    else if ((rbm_fb_bytes() == 1))
        put_block8(fb8(), x, y, w, h, in, ((key > 0xFF) ? -1 : key));
    else
        put_block(rbm_fb(), x, y, w, h, in, ((key > 0xFFFF) ? -1 : key));
}
static bool a_lr_ready(void) {
    return rbm_lr_open();
}
static uint8_t *a_lr_pattern(uint32_t *bytes) {
    uint32_t b = 0;
    uint8_t *p = rbm_lr_pattern((&b));
    if (bytes)
        *bytes = b;
    return p;
}
static uint16_t *a_lr_map(int plane) {
    return ((((plane >= 0) && (plane < rbm_lr_planes())) ? rbm_lr_map(plane)
                                                         : NULL));
}
static uint16_t *a_lr_palette(int pal) {
    return ((((pal >= 0) && (pal < rbm_lr_palettes())) ? rbm_lr_palette(pal)
                                                       : NULL));
}
static int a_lr_planes(void) {
    return rbm_lr_planes();
}
static int a_lr_palettes(void) {
    return rbm_lr_palettes();
}
// ラスタオペレーションリスト（ABI 1.2、2026-10-28）
static void a_raster_clear(void) {
    rbm_lr_raster_clear();
}
static void a_raster_backdrop(int y, uint16_t color) {
    rbm_lr_raster_backdrop(y, color);
}
static void a_raster_lowres(int y, int plane, int clut, int sx, int sy) {
    rbm_lr_raster(plane, y, clut, sx, sy);
}
static void a_raster_wave(int plane, const uint8_t *table, int n, int phase) {
    if ((n > 0))
        rbm_lr_raster_wave(plane, table, (unsigned)n, (unsigned)phase);
}
static sgx_lr_obj_t *a_lr_oam(void) {
    return (sgx_lr_obj_t *)(void *)rbm_lr_oam();
}
static sgx_lr_ctrl_t *a_lr_ctrl(void) {
    return (sgx_lr_ctrl_t *)(void *)rbm_lr_ctrl();
}
static void a_lr_commit(void) {
    rbm_lr_commit();
}
// BG 0〜3 の表示とスクロール（5.21、2026-11-29）。影に書くだけ（lr_commit で写す）
static bool a_lr_bg_set(int plane, bool enable, uint16_t sx, uint16_t sy) {
    return (
        ((plane < rbm_lr_planes()) && rbm_lr_bg_set(plane, enable, sx, sy)));
}
static bool a_lr_bg_get(int plane, bool *enable, uint16_t *sx, uint16_t *sy) {
    int x = 0, y = 0;
    if (((plane >= rbm_lr_planes()) ||
         (!rbm_lr_bg_get(plane, enable, (&x), (&y)))))
        return false;
    if (sx)
        *sx = (uint16_t)x;
    if (sy)
        *sy = (uint16_t)y;
    return true;
}
// M7（5.22、2026-11-29）。表は lowres_m7.c が持ち、mode 8/9 以外では何もしない。
static void a_lr_m7_set_affine(int32_t a, int32_t b, int32_t c, int32_t d,
                               int32_t tx, int32_t ty) {
    rbm_lr_m7_set_affine(a, b, c, d, tx, ty);
}
static void a_lr_m7_set_matrix(int32_t a, int32_t b, int32_t c, int32_t d,
                               int32_t cx, int32_t cy, int32_t shx,
                               int32_t svy) {
    rbm_lr_m7_set_matrix(a, b, c, d, cx, cy, shx, svy);
}
static void a_lr_m7_set_line(int L, int32_t u0, int32_t v0, int32_t du,
                             int32_t dv) {
    rbm_lr_m7_set_line(L, u0, v0, du, dv);
}
static void a_lr_m7_clear_lines(void) {
    rbm_lr_m7_clear_lines();
}
static void a_lr_m7_begin(void) {
    rbm_lr_m7_begin();
}
static void a_lr_m7_commit(void) {
    rbm_lr_m7_commit();
}
static void a_lr_m7_set_over(int mode) {
    rbm_lr_m7_set_over(mode);
}
static int a_lr_m7_get_over(void) {
    return rbm_lr_m7_get_over();
}
static void a_lr_m7_set_plane(int plane) {
    rbm_lr_m7_set_plane(plane);
}
static int a_lr_m7_get_plane(void) {
    return rbm_lr_m7_get_plane();
}
// オブジェクトの回転・拡大縮小（5.32、2026-12-03）。SGX の OAM は影（rbm_lr_oam）に書く。
static void a_lr_obj_set_transform(int i, unsigned rot8, int scale16) {
    if (((i >= 0) && (i < (int)RBM_LR_OBJS)))
        rbm_lr_obj_set_transform(i, rot8, scale16);
}
static void a_lr_obj_get_transform(int i, unsigned *rot8, int *scale16) {
    rbm_lr_obj_get_transform(i, rot8, scale16);
}
// PDF のベクタ文字（5.33、2026-12-04）。t のフォントのグリフ番号・寸法・送り幅・サブセット。
static uint32_t a_gfx_font_gids(int t, const char *utf8, uint32_t len,
                                uint16_t *gids, uint32_t max) {
    return gfx_ttf_gids(gfx_sys_ttf(t), utf8, len, gids, max);
}
static bool a_gfx_font_metrics(int t, sgx_font_metrics_t *o) {
    if ((!o))
        return false;
    return gfx_ttf_metrics(gfx_sys_ttf(t), (&o->upem), (&o->ascent),
                           (&o->descent), (&o->xmin), (&o->ymin), (&o->xmax),
                           (&o->ymax));
}
static uint16_t a_gfx_font_advance(int t, uint16_t gid) {
    return gfx_ttf_advance(gfx_sys_ttf(t), gid);
}
static uint32_t a_gfx_font_subset(int t, const uint16_t *gids, uint32_t ngids,
                                  uint8_t *dst, uint32_t cap) {
    return gfx_ttf_subset(gfx_sys_ttf(t), gids, ngids, dst, cap);
}
static uint8_t *a_bm_vram(void) {
    return rbm_bm8();
}
static void a_bm_palette(int i, uint16_t c) {
    if (((i >= 0) && (i < 256)))
        rbm_bm8_palette(i, c);
}
static uint16_t a_bm_palette_get(int i) {
    return ((((i >= 0) && (i < 256)) ? rbm_bm8_palette_get(i) : 0u));
}
// ABI 4.9: スペクトログラムの横循環（CD の fcdviz と同じ）
static void a_bm_wrap_clear(void) {
    bm8_wrap_clear();
}
static void a_bm_wrap_set(unsigned x, unsigned w, unsigned off) {
    bm8_wrap_set(x, w, off);
}
// 2 枚の面（2026-10-24、Doom の物のちらつき）: 後ろの面に描き、アプリ時間に表示の面へ写す（sgx_app_time）
static uint8_t *back_alloc(void) {
    if ((S->back || (!rbm_bm8())))
        return S->back;
    usb_lock();
    // モード 7 はテキスト + ビットマップ。テキスト面は残し、モード 7 で使わないローレゾ面だけを閉じる
    // （2026-10-29、Doom のちらつき。テキスト面を閉じてはいけない）
    if ((lr_is_open() && (!lr_ctrl.enable))) {
        const char *e = lr_close();
        if ((!e))
            printf("[sgx] closed the lowres plane for the back buffer\n");
    }
    vmem_lend_hold(true);
    S->back =
        vmem_alloc((SGX_BM_W * SGX_BM_H), 32, VMEM_PLANE, "sgx back buffer");
    vmem_lend_hold(false);
    if ((!S->back)) { // SRAM が足りない: PSRAM のキャッシュの窓へ（2026-10-29）
        void *p = pmem_alloc((SGX_BM_W * SGX_BM_H), 32, VMEM_PLANE,
                             "sgx back buffer (PSRAM)");
        if (p) {
            S->back = cached(p);
            S->back_psram = true;
            printf("[sgx] back buffer in PSRAM\n");
        }
    }
    if (S->back)
        memcpy(S->back, rbm_bm8(),
               (SGX_BM_W * SGX_BM_H)); // 最後に出したフレーム
    usb_unlock();
    return S->back;
}
static void back_free(void) {
    usb_lock();
    if (S->back) {
        if (S->back_psram) {
            flush(S->back, (SGX_BM_W * SGX_BM_H));
            pmem_free(uncached(S->back));
        } else
            vmem_free(S->back);
        S->back = NULL;
        S->back_psram = false;
    }
    usb_unlock();
}
static uint8_t *a_bm_back(void) {
    return back_alloc();
}
static void a_bm_present(void) {
    if ((!S->back)) {
        rbm_wait_frames(1);
        return;
    }
    S->present_req = true;
    for (unsigned i = 0; ((i < 100u) && S->present_req); (i++)) {
        sgx_stop_point();
        (void)mb_sleep_us(1000);
    }
}
// ABI 4.10: モード 7 のページ切替（コピーしない）。表裏の入れ替えはアプリ時間＝フレームの境目
static uint8_t *a_bm_page_back(void) {
    return bm8_back_page();
}
static void a_bm_flush(unsigned x, unsigned y, unsigned w, unsigned h) {
    bm8_flush(x, y, w, h);
}
static void a_bm_page_flip(void) {
    if ((!bm8_back_page())) {
        rbm_wait_frames(1);
        return;
    }
    bm8_flush_back(); // 裏ページがキャッシュ経由なら表示前に書き戻す
    S->page_flip_req = true;
    for (unsigned i = 0; ((i < 100u) && S->page_flip_req); (i++)) {
        sgx_stop_point();
        (void)mb_sleep_us(1000);
    }
}
// テキスト: Ruby と同じく端末の写し（rbterm）に書く（アプリ時間に変わった所だけテキスト面へ）
static unsigned a_text_cols(void) {
    return TEXT_COLS;
}
static unsigned a_text_rows(void) {
    return rbterm_rows();
}
static void a_text_clear(uint32_t a) {
    rbterm_clear(a);
}
static unsigned utf8_put(uint32_t cp, char *o) {
    if ((cp < 0x80u)) {
        o[0] = (char)cp;
        return 1;
    }
    if ((cp < 0x800u)) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if ((cp < 0x10000u)) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18));
    o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}
#define TR_BYTES 256u
static bool app_localize(void) {
    struct sgx_task *t = cur_task();
    return (((t && t->prog) && (t->prog->flags & SGX_F_LOCALIZE)));
}
static const char *a_translate(const char *en) {
    if ((!en))
        return "";
    if ((!app_localize()))
        return en;
    struct sgx_task *t =
        cur_task(); // app_localize が真ならタスクがある。返す文は、同じタスクの次の translate まで有効
    if ((!t->tr))
        t->tr = pmem_alloc(TR_BYTES, 4, VMEM_HEAP_HIGH, "sgx tr");
    if ((!t->tr))
        return en; // 取れなければ英語のまま
    fstr_msg_exact(en, t->tr, TR_BYTES);
    return t->tr;
}
// シェルから組み込みトラッカーを開く頼み（2026-11-04、ABI 3.4）。シェルはこれを置いて終わり、
// ファイラーが言語の後片づけのあとに tracker を開く（シェルの中で SGX の子を走らせると画面が混ざるため）。
static char tracker_req[264];
static volatile bool tracker_req_set;
static int a_request_tracker(const char *path) {
    if (((path && (*path)) && (strlen(path) >= sizeof tracker_req)))
        return -SGX_EINVAL;
    snprintf(tracker_req, sizeof tracker_req, "%s", (path ? path : ""));
    tracker_req_set = true;
    return 0;
}
bool sgx_take_tracker_request(char *out, unsigned n) {
    if ((!tracker_req_set))
        return false;
    tracker_req_set = false;
    if ((out && n))
        snprintf(out, n, "%s", tracker_req);
    return true;
}
// ---- ブロックストア（ABI 4.0、2026-11-06。中身は sgx_store.c）----
static bool path_of(const char *in, char *out, unsigned n);
static void room_begin(void);
static void room_end(void);
static int a_store_open(const sgx_store_config_t *cfg) {
    char abs[260];
    if (((!cfg) || (!path_of(cfg->path, abs, sizeof abs))))
        return -SGX_EINVAL;
    for (unsigned i = 0; (i < 3); (i++))
        if (cfg->reserved[i])
            return -SGX_EINVAL;
    if (((!(cfg->flags & SGX_STORE_READONLY)) && (!rbfs_writable(abs))))
        return -SGX_EROFS;
    room_begin(); // 作るときは書き込みの作業場が要る（ほかの書き換える口と同じ）
    const int r = sgx_store_open(cur_prog()->id, abs, cfg);
    room_end();
    return r;
}
static int a_store_close(int id) {
    return sgx_store_close(id);
}
// ---- オーバーレイ（ABI 4.1、2026-11-06。中身は sgx_ovl_fw.c / sdk/sgx/sgx_overlay.c）----
static sgx_ovl_t *ovl_core(void) {
    sgx_prog_t *g = cur_prog();
    return ((g->ovl ? sgx_ovl_fw_core(g->ovl) : NULL));
}
static int a_ovl_open(const char *path, const void *host) {
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return -SGX_EINVAL;
    sgx_prog_t *g = cur_prog();
    if (((!g->ovl) && (!(g->ovl = sgx_ovl_fw_new()))))
        return -SGX_ENOMEM;
    return sgx_ovl_fw_open(g->ovl, abs, host);
}
static int a_ovl_add_slot(uint32_t bytes) {
    sgx_prog_t *g = cur_prog();
    return ((g->ovl ? sgx_ovl_fw_add_slot(g->ovl, bytes) : -SGX_EINVAL));
}
static int a_ovl_add_slot_mem(void *base, uint32_t bytes) {
    sgx_prog_t *g = cur_prog();
    return (
        (g->ovl ? sgx_ovl_fw_add_slot_mem(g->ovl, base, bytes) : -SGX_EINVAL));
}
static int a_ovl_count(void) {
    const sgx_ovl_t *o = ovl_core();
    return ((o ? sgx_ovl_count(o) : 0));
}
static int a_ovl_find(const char *name) {
    sgx_ovl_t *o = ovl_core();
    return ((o ? sgx_ovl_find(o, name) : -SGX_EINVAL));
}
static int a_ovl_info(int m, sgx_ovl_entry_t *out) {
    sgx_ovl_t *o = ovl_core();
    return ((o ? sgx_ovl_info(o, m, out) : -SGX_EINVAL));
}
static int a_ovl_load(int s, int m) {
    sgx_ovl_t *o = ovl_core();
    return ((o ? sgx_ovl_load(o, s, m) : -SGX_EINVAL));
}
static int a_ovl_bind(int s, int m, void *f, uint32_t n) {
    sgx_ovl_t *o = ovl_core();
    return ((o ? sgx_ovl_bind(o, s, m, f, n) : -SGX_EINVAL));
}
static int a_ovl_unload(int s) {
    sgx_ovl_t *o = ovl_core();
    return ((o ? sgx_ovl_unload(o, s) : -SGX_EINVAL));
}
static int a_ovl_loaded(int s) {
    const sgx_ovl_t *o = ovl_core();
    return ((o ? sgx_ovl_loaded(o, s) : -1));
}
static int a_ovl_pin(int s) {
    sgx_ovl_t *o = ovl_core();
    return ((o ? sgx_ovl_pin(o, s) : -SGX_EINVAL));
}
static int a_ovl_unpin(int s) {
    sgx_ovl_t *o = ovl_core();
    return ((o ? sgx_ovl_unpin(o, s) : -SGX_EINVAL));
}
static uint32_t a_ovl_gen(int s) {
    const sgx_ovl_t *o = ovl_core();
    return ((o ? sgx_ovl_gen(o, s) : 0u));
}
static int a_ovl_stats(sgx_ovl_stats_t *out) {
    const sgx_ovl_t *o = ovl_core();
    if (((!o) || (!out)))
        return -SGX_EINVAL;
    *out = o->st;
    return 0;
}
static void a_ovl_close(void) {
    sgx_prog_t *g = cur_prog();
    if (g->ovl)
        sgx_ovl_fw_close(g->ovl);
}
static void *a_store_get(int id, uint32_t block) {
    return sgx_store_get(id, block);
}
static int a_store_release(void *p, int dirty) {
    return sgx_store_release(p, dirty);
}
static int a_store_prefetch(int id, uint32_t block, uint32_t count) {
    return sgx_store_prefetch(id, block, count);
}
static int a_store_flush(int id) {
    return sgx_store_flush(id);
}
static int a_store_stats(int id, sgx_store_stats_t *out) {
    return sgx_store_stats(id, out);
}
static int a_store_error(int id) {
    return sgx_store_error(id);
}
static unsigned a_text_put(unsigned col, unsigned row, uint32_t cp,
                           uint32_t attr) {
    char b[4];
    const unsigned n = utf8_put(cp, b);
    return rbterm_put_at(col, row, b, n, attr);
}
// UTF-8 の文の画面の上の幅（全角 2）。訳を元の幅へ埋め直すため
static unsigned utf8_cols(const char *s) {
    unsigned w = 0;
    for (const unsigned char *p = (const unsigned char *)s; (*p);) {
        uint32_t cp = (*(p++));
        unsigned k = (((cp >= 0xF0u)
                           ? 3u
                           : ((cp >= 0xE0u) ? 2u : ((cp >= 0xC0u) ? 1u : 0u))));
        cp &= (((k == 3u) ? 0x07u
                          : ((k == 2u) ? 0x0Fu : ((k == 1u) ? 0x1Fu : 0x7Fu))));
        while (((k--) && (((*p) & 0xC0u) == 0x80u)))
            cp = (((cp << 6) | ((*(p++)) & 0x3Fu)));
        w += text_cell_width(cp);
    }
    return w;
}
static unsigned a_text_puts(unsigned col, unsigned row, const char *s,
                            uint32_t attr) {
    if ((!app_localize()))
        return rbterm_put_at(col, row, s, (unsigned)strlen(s), attr);
    const char *out = a_translate(s);
    // まるごとで当たらず、後ろを空白で埋めた文（トラッカーの窓の行・幅をそろえた欄）は、空白を除いて引き、訳を元の幅まで
    // 空白で埋め直す（2026-11-21。埋めた文は表の鍵と一致せず、英語のままだった）
    const size_t n = strlen(s);
    if (((((!strcmp(out, s)) && (n > 1u)) && (n < 200u)) &&
         (s[(n - 1)] == ' '))) {
        char key[200];
        size_t m = n;
        while (((m > 0u) && (s[(m - 1)] == ' ')))
            m--;
        if ((m > 0u)) {
            memcpy(key, s, m);
            key[m] = 0;
            const char *t = a_translate(key);
            if (strcmp(t, key)) {
                char buf[TR_BYTES];
                snprintf(buf, sizeof buf, "%s", t);
                const unsigned want = utf8_cols(s), have = utf8_cols(buf);
                size_t l = strlen(buf);
                for (unsigned c = have; ((c < want) && ((l + 1u) < sizeof buf));
                     (c++))
                    buf[(l++)] = ' ';
                buf[l] = 0;
                return rbterm_put_at(col, row, buf, (unsigned)l, attr);
            }
        }
        out = s;
    }
    return rbterm_put_at(col, row, out, (unsigned)strlen(out), attr);
}
static bool a_text_get(unsigned col, unsigned row, uint32_t *cp,
                       uint32_t *attr) {
    uint16_t c = 0;
    uint32_t a = 0;
    const bool ok = rbterm_cell(col, row, (&c), (&a));
    if (cp)
        *cp = c;
    if (attr)
        *attr = a;
    return ok;
}
static uint16_t a_text_palette_get(unsigned i) {
    return text_get_palette((i & 15u));
}
static uint32_t a_term_attr(void) {
    return rbterm_attr();
}
static void a_term_set_attr(uint32_t a) {
    rbterm_set_attr(a);
}
static void a_term_locate(unsigned x, unsigned y) {
    rbterm_locate(x, y);
}
static void a_term_cursor(unsigned *x, unsigned *y) {
    unsigned a = 0, b = 0;
    rbterm_cursor((&a), (&b));
    if (x)
        *x = a;
    if (y)
        *y = b;
}
static void a_term_clear(uint32_t a) {
    rbterm_clear(a);
}
static bool a_font_glyph(uint32_t cp, uint16_t rows[16], bool *half) {
    bool h = true;
    const bool ok = font_get_glyph(cp, rows, (&h));
    if (half)
        *half = h;
    return ok;
}

// ---- 入力 ----
static int a_key(bool wait) {
    const int k = rbm_key(wait);
    return ((((k >= 0) && (k & 0x8000)) ? ((k & 0x7FFF) | SGX_KEY_UART) : k));
}
static void a_key_clear(void) {
    rbm_key_clear();
}
static bool a_key_down(int k) {
    return rbm_key_down(k);
}
static bool a_keyboard(void) {
    return rbm_keyboard();
}
static void a_mouse(sgx_mouse_t *o) {
    rbm_mouse((rbm_mouse_t *)(void *)o);
}
static void a_tablet(sgx_tablet_t *o) {
    rbm_tablet((rbm_tablet_t *)(void *)o);
}
static bool a_pad(int i, sgx_pad_t *o) {
    return rbm_pad(i, (rbm_pad_t *)(void *)o);
}
static bool a_pad_rumble(int i, uint8_t weak, uint8_t strong) {
    return rbm_pad_rumble(i, weak, strong);
}
static bool a_pad_ex(int i, sgx_pad_ex_t *o) {
    if ((!o))
        return false;
    rbm_pad_ex_t v;
    if ((!rbm_pad_ex(i, (&v))))
        return false;
    memcpy((&o->base), (&v.base), sizeof o->base);
    o->buttons_raw = v.buttons_raw;
    o->layout = v.layout;
    return true;
}

// ---- 音 ----
static bool ch_ok(unsigned ch) {
    if ((!snd_is_open()))
        snd_open();
    return ((ch < snd_port_count()));
}
static unsigned a_snd_ports(void) {
    return snd_port_count();
}
static bool a_snd_open(void) {
    if ((!snd_is_open()))
        snd_open();
    return true;
}
static bool a_snd_note_on(unsigned ch, unsigned n, unsigned v) {
    return ((ch_ok(ch) && snd_note_on(ch, n, v)));
}
static bool a_snd_note_off(unsigned ch) {
    return ((ch_ok(ch) && snd_note_off(ch)));
}
static bool a_snd_volume(unsigned ch, unsigned v) {
    return ((ch_ok(ch) && snd_volume(ch, v)));
}
static bool a_snd_expression(unsigned ch, unsigned v) {
    return ((ch_ok(ch) && snd_expression(ch, v)));
}
static bool a_snd_adsr(unsigned ch, unsigned a, unsigned d, unsigned s,
                       unsigned r) {
    return ((ch_ok(ch) && snd_adsr(ch, a, d, s, r)));
}
static bool a_snd_wave(unsigned ch, unsigned w) {
    return (((ch_ok(ch) && (w < AUDIO_WAVE_COUNT)) && snd_wave(ch, w)));
}
static bool a_snd_bend(unsigned ch, int b, unsigned range) {
    return ((ch_ok(ch) && snd_bend(ch, b, range)));
}
static bool a_snd_freq_mhz(unsigned ch, uint32_t mhz) {
    return ((ch_ok(ch) && snd_freq(ch, ((float)mhz / 1000.0f))));
}
static bool a_snd_all_off(void) {
    return ((snd_is_open() ? snd_all_off() : true));
}
static bool a_snd_master(unsigned v) {
    if ((!snd_is_open()))
        snd_open();
    return snd_master(((v > 127u) ? 127u : v));
}
static unsigned a_snd_mode(unsigned ch) {
    return ((ch_ok(ch) ? snd_mode(ch) : 0u));
}
static bool a_snd_set_mode(unsigned ch, unsigned m) {
    return ((ch_ok(ch) && snd_set_mode(ch, m)));
}
static unsigned a_snd_level(unsigned ch) {
    return ((ch_ok(ch) ? snd_level(ch) : 0u));
}
static unsigned a_snd_phase(unsigned ch) {
    return ((ch_ok(ch) ? snd_phase(ch) : 0u));
}
static bool a_seq_play(const void *d, uint32_t n, bool loop, const char **why) {
    if ((!snd_is_open()))
        snd_open();
    return sndseq_play(d, n, loop, why);
}
static void a_seq_stop(void) {
    sndseq_stop();
}
static bool a_seq_pause(bool p) {
    return sndseq_pause(p);
}
static bool a_seq_playing(void) {
    return sndseq_playing();
}
static bool a_seq_paused(void) {
    return sndseq_paused();
}
static uint32_t a_seq_position_ms(void) {
    return sndseq_position_ms();
}
static uint32_t a_seq_length_ms(void) {
    return sndseq_length_ms();
}
static void a_seq_tempo(unsigned pct) {
    sndseq_tempo(pct);
}
static bool a_seq_sfx(const void *d, uint32_t n, unsigned ch,
                      const char **why) {
    if ((!ch_ok(ch))) {
        if (why)
            *why = "no such channel";
        return false;
    }
    return sndseq_sfx(d, n, ch, why);
}
static void a_seq_sfx_stop(unsigned ch) {
    if (ch_ok(ch))
        sndseq_sfx_stop(ch);
}
static bool a_seq_sfx_playing(unsigned ch) {
    return ((ch_ok(ch) && sndseq_sfx_playing(ch)));
}
static void a_seq_reserve(unsigned ch, bool on) {
    if (ch_ok(ch))
        sndseq_reserve(ch, on);
}
// PCM を混ぜる（2026-10-24、Doom の効果音から）: 最後のポートを流しで。混ぜるのはアプリ時間（sgx_app_time）
static volatile bool pcm_req_open, pcm_req_close;
static bool a_pcm_open(unsigned rate, unsigned n) {
    if (((((rate < 8000u) || (rate > 48000u)) || (!n)) || (n > PCM_CH_MAX)))
        return false;
    if (S->pcm_open)
        return true;
    S->pcm_rate = rate;
    S->pcm_n = n;
    for (unsigned i = 0; (i < PCM_CH_MAX); (i++))
        S->pcm[i].on = false;
    pcm_req_open = true; // 開くのはアプリ時間（audio_stream）
    for (unsigned i = 0; ((i < 200u) && pcm_req_open); (i++))
        (void)mb_sleep_us(1000);
    return S->pcm_open;
}
static void a_pcm_close(void) {
    if ((!S->pcm_open))
        return;
    pcm_req_close = true;
    for (unsigned i = 0; ((i < 200u) && pcm_req_close); (i++))
        (void)mb_sleep_us(1000);
}
static bool a_pcm_play(unsigned ch, const void *smp, uint32_t count,
                       unsigned format, unsigned rate, unsigned vl,
                       unsigned vr) {
    if (((((((!S->pcm_open) || (ch >= S->pcm_n)) || (!smp)) || (!count)) ||
          (!rate)) ||
         (format > SGX_PCM_S16)))
        return false;
    pcm_ch_t *c = (&S->pcm[ch]);
    c->on = false;
    c->data = smp;
    c->count = count;
    c->format = (uint8_t)format;
    c->pos_q16 = 0;
    c->step_q16 = (uint32_t)(((uint64_t)rate << 16) / S->pcm_rate);
    c->vol_l = (uint16_t)((vl > 255u) ? 255u : vl);
    c->vol_r = (uint16_t)((vr > 255u) ? 255u : vr);
    c->on = true;
    return true;
}
static void a_pcm_set_volume(unsigned ch, unsigned vl, unsigned vr) {
    if ((ch >= PCM_CH_MAX))
        return;
    S->pcm[ch].vol_l = (uint16_t)((vl > 255u) ? 255u : vl);
    S->pcm[ch].vol_r = (uint16_t)((vr > 255u) ? 255u : vr);
}
static void a_pcm_stop(unsigned ch) {
    if ((ch < PCM_CH_MAX))
        S->pcm[ch].on = false;
}
static bool a_pcm_playing(unsigned ch) {
    return (((ch < PCM_CH_MAX) && S->pcm[ch].on));
}

// ---- SGX ABI 4.2: voice ごとのストリーム ----
// 開閉はアプリ時間（stream_app_time）に片づける。書き込みはリングへ直接。
static int a_stream_open(unsigned port, unsigned rate) {
    if (((S == NULL) || (port >= AUDIO_MAX_VOICES)))
        return -SGX_EINVAL;
    if (((rate < 8000u) || (rate > 96000u)))
        return -SGX_EINVAL;
    if ((!snd_is_open()))
        snd_open();
    if ((port >= snd_port_count()))
        return -SGX_EINVAL;
    if (((stream_owner[port] != NULL) && (stream_owner[port] != P)))
        return -SGX_EBUSY;
    if (((stream_owner[port] == NULL) && audio_stream_active_voice(port)))
        return -SGX_EBUSY;
    if ((S->pcm_open && (port == S->pcm_port)))
        return -SGX_EBUSY;
    if (S->stream_open[port])
        return 0;

    stream_owner[port] = P;
    S->stream_rate[port] = rate;
    S->stream_err[port] = 0;
    S->stream_req_open[port] = true;
    for (unsigned i = 0; (((i < 200u) && (!S->stream_open[port])) &&
                          (S->stream_err[port] == 0));
         (i++))
        (void)mb_sleep_us(1000);
    if ((!S->stream_open[port])) {
        // アプリ時間が来ない場合の保険（書き込みはアプリ時間に頼らない）
        S->stream_req_open[port] = false;
        sndseq_reserve(port, true);
        snd_set_mode(port, SND_MODE_STREAM);
        audio_stream_start_voice(port, rate);
        if (audio_stream_active_voice(port)) {
            S->stream_open[port] = true;
            S->stream_err[port] = 0;
        }
    }
    if ((!S->stream_open[port])) {
        const int e =
            ((S->stream_err[port] ? S->stream_err[port] : -SGX_EBUSY));
        S->stream_req_open[port] = false;
        stream_owner[port] = NULL;
        return e;
    }
    return 0;
}

static int a_stream_write(unsigned port, const int16_t *stereo,
                          unsigned frames) {
    if (((((S == NULL) || (port >= AUDIO_MAX_VOICES)) ||
          (stream_owner[port] != P)) ||
         (!S->stream_open[port])))
        return -SGX_EINVAL;
    if (((stereo == NULL) || (frames == 0u)))
        return 0;
    return (int)audio_stream_write_voice(port, stereo, frames);
}

static unsigned a_stream_space(unsigned port) {
    if (((((S == NULL) || (port >= AUDIO_MAX_VOICES)) ||
          (stream_owner[port] != P)) ||
         (!S->stream_open[port])))
        return 0;
    return audio_stream_space_voice(port);
}

static void a_stream_close(unsigned port) {
    if ((((S == NULL) || (port >= AUDIO_MAX_VOICES)) ||
         (stream_owner[port] != P)))
        return;
    if (S->stream_open[port]) {
        S->stream_req_close[port] = true;
        for (unsigned i = 0; ((i < 200u) && S->stream_open[port]); (i++))
            (void)mb_sleep_us(1000);
        if (S->stream_open[port]) { // アプリ時間が来ないときの保険
            audio_stream_stop_voice(port);
            snd_set_mode(port, SND_MODE_WT);
            sndseq_reserve(port, false);
            S->stream_open[port] = false;
            S->stream_req_close[port] = false;
        }
    }
    stream_owner[port] = NULL;
}

static unsigned a_stream_underruns(unsigned port) {
    if (((((S == NULL) || (port >= AUDIO_MAX_VOICES)) ||
          (stream_owner[port] != P)) ||
         (!S->stream_open[port])))
        return 0;
    return audio_stream_underruns_voice(port);
}

// ---- 音楽の口（ABI 4.4、src/audio/music/music.c）----
static int a_music_play_mem(const void *data, uint32_t len, unsigned flags) {
    if ((audio_voice_count() == 0))
        return -SGX_ENODEV; // F ボードなど音源の無い基板
    return ((music_play_mem(data, len, flags) ? -SGX_EIO : 0));
}
static int a_music_play(const char *path, unsigned flags) {
    char abs[200];
    if (((!path) || (!rb_path_resolve(P->dir, path, abs, sizeof abs))))
        return -SGX_EINVAL;
    if ((audio_voice_count() == 0))
        return -SGX_ENODEV; // F ボードなど音源の無い基板
    return ((music_play(abs, flags) ? -SGX_EIO : 0));
}
static unsigned a_midi_available(void) {
    return ((midi_available() ? 1u : 0u));
}
static unsigned a_midi_read(uint8_t *buf, unsigned max) {
    return midi_read(buf, max);
}
static unsigned a_midi_write(const uint8_t *buf, unsigned len) {
    return midi_write(buf, len);
}
static unsigned a_midi_available_bytes(void) {
    return midi_available_bytes();
}
static unsigned a_midi_usb_available(void) {
    return ((midi_usb_available() ? 1u : 0u));
}
static void a_midi_set_route(unsigned in_mask, unsigned out_mask) {
    midi_set_route(in_mask, out_mask);
}
static unsigned a_midi_input_route(void) {
    return midi_input_route();
}
static unsigned a_midi_output_route(void) {
    return midi_output_route();
}

// GPIO / PIO2（ABI 5.0）。中身は gpio/userio.c。
static int a_gpio_init(unsigned pin) {
    return userio_gpio_init(pin);
}
static int a_gpio_set_dir(unsigned pin, bool out) {
    return userio_gpio_set_dir(pin, out);
}
static int a_gpio_set_pull(unsigned pin, int pull) {
    return userio_gpio_set_pull(pin, pull);
}
static int a_gpio_set_function(unsigned pin, unsigned func) {
    return userio_gpio_set_function(pin, func);
}
static void a_gpio_put(unsigned pin, bool value) {
    userio_gpio_put(pin, value);
}
static bool a_gpio_get(unsigned pin) {
    return userio_gpio_get(pin);
}
static int a_pio2_available(void) {
    return userio_pio2_available();
}
static uint32_t a_pio_available_mask(void) {
    return userio_pio_available_mask();
}
static int a_pio_select(int pio_idx) {
    return userio_pio_select(pio_idx);
}
static int a_pio_set_gpio_base(unsigned pio_idx, unsigned base) {
    return userio_pio_set_gpio_base(pio_idx, base);
}
static int a_pio2_load(const uint16_t *insns, unsigned count) {
    return userio_pio2_load(insns, count);
}
static int a_pio2_insn(unsigned index, unsigned insn) {
    return userio_pio2_insn(index, insn);
}
static int a_pio2_load_staged(unsigned count) {
    return userio_pio2_load_staged(count);
}
static int a_pio2_gpio_init(unsigned pin) {
    return userio_pio2_gpio_init(pin);
}
static int a_pio2_sm_claim(unsigned sm) {
    return userio_pio2_sm_claim(sm);
}
static int a_pio2_sm_unclaim(unsigned sm) {
    return userio_pio2_sm_unclaim(sm);
}
static int a_pio2_sm_config(unsigned sm, unsigned offset, unsigned clkdiv_int,
                            unsigned clkdiv_frac8, unsigned wrap_top,
                            unsigned wrap_bottom, unsigned fifo_join) {
    return userio_pio2_sm_config(sm, offset, clkdiv_int, clkdiv_frac8, wrap_top,
                                 wrap_bottom, fifo_join);
}
static int a_pio2_sm_pins(unsigned sm, unsigned out_base, unsigned out_count,
                          unsigned set_base, unsigned set_count,
                          unsigned in_base, unsigned sideset_base,
                          unsigned sideset_count, unsigned sideset_opt,
                          unsigned sideset_pindirs, unsigned jmp_pin) {
    return userio_pio2_sm_pins(sm, out_base, out_count, set_base, set_count,
                               in_base, sideset_base, sideset_count,
                               sideset_opt, sideset_pindirs, jmp_pin);
}
static int a_pio2_sm_shift(unsigned sm, unsigned out_dir, unsigned out_auto,
                           unsigned out_thresh, unsigned in_dir,
                           unsigned in_auto, unsigned in_thresh) {
    return userio_pio2_sm_shift(sm, out_dir, out_auto, out_thresh, in_dir,
                                in_auto, in_thresh);
}
static int a_pio2_sm_clkdiv(unsigned sm, unsigned div_int, unsigned frac8) {
    return userio_pio2_sm_clkdiv(sm, div_int, frac8);
}
static int a_pio2_sm_enable(unsigned sm, bool on) {
    return userio_pio2_sm_enable(sm, on);
}
static void a_pio2_sm_restart(unsigned sm) {
    userio_pio2_sm_restart(sm);
}
static void a_pio2_sm_clear_fifos(unsigned sm) {
    userio_pio2_sm_clear_fifos(sm);
}
static void a_pio2_sm_exec(unsigned sm, unsigned insn) {
    userio_pio2_sm_exec(sm, insn);
}
static int a_pio2_sm_put(unsigned sm, uint32_t value) {
    return userio_pio2_sm_put(sm, value);
}
static int a_pio2_sm_get(unsigned sm, uint32_t *value) {
    return userio_pio2_sm_get(sm, value);
}
static unsigned a_pio2_sm_tx_level(unsigned sm) {
    return userio_pio2_sm_tx_level(sm);
}
static unsigned a_pio2_sm_rx_level(unsigned sm) {
    return userio_pio2_sm_rx_level(sm);
}
static bool a_pio2_sm_tx_full(unsigned sm) {
    return userio_pio2_sm_tx_full(sm);
}
static bool a_pio2_sm_rx_empty(unsigned sm) {
    return userio_pio2_sm_rx_empty(sm);
}
static int a_pio2_sm_set_pins(unsigned sm, unsigned base, uint32_t values,
                              unsigned count) {
    return userio_pio2_sm_set_pins(sm, base, values, count);
}
static int a_pio2_sm_set_pindirs(unsigned sm, unsigned base, uint32_t dirs,
                                 unsigned count) {
    return userio_pio2_sm_set_pindirs(sm, base, dirs, count);
}
static void a_pio2_sm_drain_tx(unsigned sm) {
    userio_pio2_sm_drain_tx(sm);
}
static uint32_t a_pio2_irq_flags(void) {
    return userio_pio2_irq_flags();
}
static void a_pio2_irq_clear(uint32_t mask) {
    userio_pio2_irq_clear(mask);
}

// ADC（ABI 5.1）。中身は audio/adcin.c。
static int a_adc_read(unsigned pin) {
    const int r = adcin_read(pin);
    return (((r == -1) ? -SGX_EINVAL : ((r == -2) ? -SGX_EBUSY : r)));
}
static int a_adc_start(unsigned pin_l, unsigned pin_r) {
    if (((pin_l == 0u) && (pin_r == 0u))) {
        pin_l = board_adc_left_pin();
        pin_r = board_adc_right_pin();
    }
    const char *why = adcin_start_pins(pin_l, pin_r);
    if ((!why))
        return 0;
    if ((!strcmp(why, "bad ADC pins")))
        return -SGX_EINVAL;
    if ((!strcmp(why, "no memory")))
        return -SGX_ENOMEM;
    if ((!strcmp(why, "no audio")))
        return -SGX_ENODEV;
    if (((!strcmp(why, "already running")) || strstr(why, "busy")))
        return -SGX_EBUSY;
    return -SGX_EIO;
}
static void a_adc_stop(void) {
    adcin_stop();
}
static bool a_adc_active(void) {
    return adcin_active();
}
static void a_adc_stats(sgx_adc_stats_t *out) {
    if (out)
        adcin_stats((adcin_stats_t *)(void *)out);
}
static unsigned a_adc_pins(uint8_t *out, unsigned max) {
    return adcin_pin_list(out, max);
}
static bool a_adc_can_read(unsigned pin) {
    return adcin_pin_ok(pin);
}
static int a_adc_capture(unsigned pin_l, unsigned pin_r, uint16_t *out,
                         unsigned frames) {
    // 【2026-11-27】止めの頼みで途中でやめる（以前は最大 10 秒止められなかった）。やめたら -SGX_ECANCELED
    const int r =
        adcin_capture_cancelable(pin_l, pin_r, out, frames, a_stop_requested);
    return (((r == -1)
                 ? -SGX_EINVAL
                 : ((r == -2)
                        ? -SGX_EBUSY
                        : ((r == -3) ? -SGX_EBUSY
                                     : ((r == -4) ? -SGX_ENODEV
                                                  : ((r == -5) ? -SGX_ECANCELED
                                                               : r))))));
}
static int a_adc_temperature_mc(int32_t *out) {
    return ((adcin_temperature_mc(out) ? 0 : -SGX_EBUSY));
}

static void a_music_stop(void) {
    music_stop();
}
static void a_music_pause(bool pause) {
    music_pause(pause);
}
static void a_music_volume(unsigned vol) {
    music_volume(vol);
}
static void a_music_info(sgx_music_info_t *out) {
    if (out)
        music_info((music_info_t *)out);
}
static int a_music_seek(uint32_t ms) {
    return ((music_seek(ms) ? -SGX_ENOTSUP : 0));
}
static int a_music_settings_reload(void) {
    return music_settings_reload();
}
static unsigned a_music_ssg_pct(void) {
    return music_ssg_pct();
}
static unsigned a_music_sn_pct(void) {
    return music_sn_pct();
}
static uint32_t a_music_voice_chip(unsigned port) {
    return music_voice_chip(port);
}
static unsigned a_music_tap(int16_t *out, unsigned frames) {
    return music_tap(out, frames);
}
static int a_music_render_wav(const char *in, const char *out) {
    return ((music_render_wav(in, out) ? -SGX_EIO : 0));
}
static unsigned a_music_render_progress(void) {
    return music_render_progress();
}
static int a_mouse_warp(int x, int y) {
    mcursor_warp(x, y);
    return 0;
}

static void pcm_mix(void) {
    static int16_t out[PCM_FRAMES * 2u];
    unsigned guard = 0;
    while (((audio_stream_space_voice(S->pcm_port) >= PCM_FRAMES) &&
            ((guard++) < 8u))) {
        int32_t acc[PCM_FRAMES * 2u];
        memset(acc, 0, sizeof acc);
        for (unsigned k = 0; (k < S->pcm_n); (k++)) {
            pcm_ch_t *c = (&S->pcm[k]);
            if ((!c->on))
                continue;
            for (unsigned i = 0; (i < PCM_FRAMES); (i++)) {
                const uint32_t p = ((c->pos_q16 >> 16));
                if ((p >= c->count)) {
                    c->on = false;
                    break;
                }
                const int s =
                    (((c->format == SGX_PCM_U8)
                          ? (((int)c->data[p] - 128) << 8)
                          : ((const int16_t *)(const void *)c->data)[p]));
                acc[(2u * i)] += (((s * c->vol_l) / 255));
                acc[((2u * i) + 1u)] += (((s * c->vol_r) / 255));
                c->pos_q16 += c->step_q16;
            }
        }
        for (unsigned i = 0; (i < (PCM_FRAMES * 2u)); (i++))
            out[i] = (int16_t)((acc[i] > 32767)
                                   ? 32767
                                   : ((acc[i] < -32768) ? -32768 : acc[i]));
        audio_stream_write_voice(S->pcm_port, out, PCM_FRAMES);
    }
}
static void pcm_app_time(void) {
    if (pcm_req_open) {
        if ((!snd_is_open()))
            snd_open();
        const unsigned nports = snd_port_count();
        if ((nports == 0u)) {
            S->pcm_open = false;
            pcm_req_open = false;
        } else {
            S->pcm_port = ((nports - 1u));
            if (((stream_owner[S->pcm_port] != NULL) ||
                 audio_stream_active_voice(S->pcm_port))) {
                S->pcm_open = false;
                pcm_req_open = false;
            } else {
                sndseq_reserve(S->pcm_port, true); // BGM に使わせない
                snd_set_mode(S->pcm_port, SND_MODE_STREAM);
                audio_stream_start_voice(S->pcm_port, S->pcm_rate);
                S->pcm_open = true;
                pcm_req_open = false;
            }
        }
    }
    if ((pcm_req_close || ((!S->active) && S->pcm_open))) {
        for (unsigned i = 0; (i < PCM_CH_MAX); (i++))
            S->pcm[i].on = false;
        if (S->pcm_open) {
            audio_stream_stop_voice(S->pcm_port);
            snd_set_mode(S->pcm_port, SND_MODE_WT);
            sndseq_reserve(S->pcm_port, false);
        }
        S->pcm_open = false;
        pcm_req_close = false;
    }
    if (S->pcm_open) {
        pcm_mix();
        audio_stream_poll_voice(S->pcm_port);
    }
}

// SGX ABI 4.2: voice ごとのストリームの開閉はアプリ時間に片づける
static void stream_app_time(void) {
    for (unsigned p = 0; (p < AUDIO_MAX_VOICES); (p++)) {
        if (S->stream_req_close[p]) {
            if (S->stream_open[p]) {
                audio_stream_stop_voice(p);
                snd_set_mode(p, SND_MODE_WT);
                sndseq_reserve(p, false);
            }
            S->stream_open[p] = false;
            S->stream_req_close[p] = false;
            continue;
        }
        if (S->stream_req_open[p]) {
            if ((!snd_is_open()))
                snd_open();
            if ((p >= snd_port_count())) {
                S->stream_err[p] = -SGX_EINVAL;
                S->stream_req_open[p] = false;
                continue;
            }
            sndseq_reserve(p, true);
            snd_set_mode(p, SND_MODE_STREAM);
            audio_stream_start_voice(p, S->stream_rate[p]);
            if (audio_stream_active_voice(p)) {
                S->stream_open[p] = true;
                S->stream_err[p] = 0;
            } else {
                S->stream_err[p] = -SGX_EIO;
            }
            S->stream_req_open[p] = false;
        }
    }
}

// ---- ファイル（パスはプログラムのフォルダから解く）----
static bool path_of(const char *in, char *out, unsigned n) {
    return ((in && rb_path_resolve(P->dir, in, out, n)));
}
// 書き換える操作の間は SRAM を空ける（2026-10-24、Doom から）: 開いている大きいファイルの受け場（各 16KB）と後ろの面（64KB）を返す。
// NTFS の書き込みの作業場は約 43KB、exFAT・NTFS の流し読みの受け場は 32KB。後ろの面は終わったら取り直す（番地が変わることがある）
static bool room_back;
static void room_begin(void) {
    if ((!S))
        return; // 走っているプログラムからしか呼ばれないが、念のため
    for (unsigned k = 0; (k < MAX_PROGS); (k++))
        if ((S->prog[k].used && S->prog[k].ra))
            for (unsigned i = 0; (i < MAX_RA); (i++))
                if (S->prog[k].ra[i].used)
                    rbfs_ra_release((&S->prog[k].ra[i].ra));
    room_back = ((S->back != NULL));
    if (room_back)
        back_free();
}
static void room_end(void) {
    if (room_back)
        back_alloc();
}
static const char *a_strerror(int e) {
    return (((e == SGX_EBUSY) ? "Device or resource busy"
                              : rbfs_strerror((rbfs_err_t)e)));
}
static int a_stat(const char *path, sgx_stat_t *st) {
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return SGX_EINVAL;
    rbfs_st_t s;
    const rbfs_err_t e = rbfs_stat_ex(abs, (&s));
    if (((!e) && st))
        memcpy(st, (&s), sizeof s);
    return (int)e;
}
typedef struct {
    sgx_dirent_fn fn;
    void *user;
} list_ctx_t;
static void list_cb(const rbfs_entry_t *e, void *user) {
    const list_ctx_t *c = user;
    const sgx_dirent_t d = {e->name, e->name_len, e->is_dir,
                            e->attr, e->size,     e->mtime};
    c->fn((&d), c->user);
}
static int a_list(const char *dir, sgx_dirent_fn fn, void *user) {
    char abs[260];
    if (((!fn) || (!path_of(dir, abs, sizeof abs))))
        return SGX_EINVAL;
    list_ctx_t c = {fn, user};
    bool trunc = false;
    return (int)rbfs_list_ex(abs, list_cb, (&c), (&trunc));
}
static int a_read_file(const char *path, void *dst, uint32_t max,
                       uint32_t *got) {
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return SGX_EINVAL;
    bool dir = false;
    uint32_t size = 0;
    rbfs_err_t e = rbfs_stat(abs, (&dir), (&size));
    if (((!e) && dir))
        e = RBFS_EISDIR;
    uint32_t g = 0;
    if ((!e)) {
        room_begin();
        e = rbfs_read(abs, dst, ((size < max) ? size : max), (&g));
        room_end();
    }
    if (got)
        *got = g;
    return (int)e;
}
static int a_write_file(const char *path, const void *src, uint32_t len) {
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return SGX_EINVAL;
    room_begin();
    const rbfs_err_t e =
        rbfs_write(abs, (len ? src : (const uint8_t *)""), len);
    room_end();
    return (int)e;
}
static int a_remove(const char *path) {
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return SGX_EINVAL;
    room_begin();
    const rbfs_err_t e = rbfs_delete(abs);
    room_end();
    return (int)e;
}
static int a_mkdir(const char *path) {
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return SGX_EINVAL;
    room_begin();
    const rbfs_err_t e = rbfs_mkdir(abs);
    room_end();
    return (int)e;
}
static int a_rename(const char *from, const char *to) {
    char a[260], b[260];
    if (((!path_of(from, a, sizeof a)) || (!path_of(to, b, sizeof b))))
        return SGX_EINVAL;
    room_begin();
    const rbfs_err_t e = rbfs_rename(a, b);
    room_end();
    return (int)e;
}
static int a_set_attr(const char *path, uint8_t attr) {
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return SGX_EINVAL;
    room_begin();
    const rbfs_err_t e = rbfs_set_attr(abs, attr);
    room_end();
    return (int)e;
}
static bool a_writable(const char *path) {
    char abs[260];
    return ((path_of(path, abs, sizeof abs) && rbfs_writable(abs)));
}
static sgx_file_t *a_ra_open(const char *path, int *err) {
    char abs[260];
    int e = SGX_EINVAL;
    sgx_file_t *f = NULL;
    if (path_of(path, abs, sizeof abs)) {
        e = SGX_ENOMEM;
        sgx_prog_t *g = P;
        for (unsigned i = 0; (g->ra && (i < MAX_RA)); (i++))
            if ((!g->ra[i].used)) {
                f = (&g->ra[i]);
                break;
            }
        if (f) {
            e = (int)rbfs_ra_open(abs, (&f->ra));
            if ((!e))
                f->used = true;
            else
                f = NULL;
        }
    }
    if (err)
        *err = e;
    return f;
}
static int a_ra_read(sgx_file_t *f, uint32_t off, void *dst, uint32_t len) {
    return (((f && f->used) ? (int)rbfs_ra_read((&f->ra), off, dst, len)
                            : SGX_EINVAL));
}
static uint32_t a_ra_size(sgx_file_t *f) {
    return (((f && f->used) ? f->ra.size : 0u));
}
// ABI 5.6（2026-11-14）: 0 のファイルを作る（流し書きで 0 を書く。終わるまで下回りを持つ）・その場へ書く
static uint32_t cf_left;
static uint32_t cf_pull(uint8_t *dst, uint32_t max) {
    const uint32_t n = (((cf_left < max) ? cf_left : max));
    for (uint32_t i = 0; (i < n); (i++))
        dst[i] =
            0; // memset はフラッシュかもしれない（USB のタスクから呼ばれる）
    cf_left -= n;
    return n;
}
static int a_create_file(const char *path, uint32_t size) {
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return SGX_EINVAL;
    if (((abs[0] == 'S') || (abs[0] == 's')))
        return SGX_EROFS; // S: は ra_write で書けない（書き込みはアプリ時間だけ）
    room_begin();
    cf_left = size;
    rbfs_err_t e = rbfs_write_stream_begin(abs, size, cf_pull);
    if ((!e))
        e = rbfs_write_stream_end();
    room_end();
    return (int)e;
}
// ---- 圧縮と書庫（5.12、2026-11-17、src/archive/arcfw.h）----
static int arc_err(int e) {
    switch (e) {
    case ARC_OK:
        return 0;
    case ARC_ENOMEM:
        return -SGX_ENOMEM;
    case ARC_EDATA:
        return -SGX_EDATA;
    case ARC_EUNSUP:
        return -SGX_ENOTSUP;
    case ARC_ECANCEL:
        return -SGX_ECANCELED;
    case ARC_EINVAL:
        return -SGX_EINVAL;
    case ARC_ENOENT:
        return -SGX_ENOENT;
    default:
        return -SGX_EIO;
    }
}
typedef struct {
    const sgx_arc_cb_t *cb;
} arc_tick_t;
static bool arc_tick_cb(void *u, uint64_t in, uint64_t out, const char *name) {
    const arc_tick_t *t = (const arc_tick_t *)u;
    if (a_stop_requested())
        return false;
    return (
        ((!(t->cb && t->cb->tick)) || t->cb->tick(t->cb->user, in, out, name)));
}
static int a_arc_mem(unsigned op, unsigned fmt, int level, const void *src,
                     uint32_t n, void *dst, uint32_t cap, uint32_t *out_n) {
    if ((((fmt >= ARC_FMT_COUNT) || ((!src) && n)) || ((!dst) && cap)))
        return -SGX_EINVAL;
    return arc_err(arcfw_mem((op == SGX_ARC_COMPRESS), (arc_fmt_t)fmt, level,
                             src, n, dst, cap, out_n));
}
static int a_arc_file(unsigned op, unsigned fmt, int level, const char *in,
                      const char *out, const sgx_arc_cb_t *cb) {
    char ai[260], ao[260];
    if (((!path_of(in, ai, sizeof ai)) || (!path_of(out, ao, sizeof ao))))
        return -SGX_EINVAL;
    if (((op == SGX_ARC_COMPRESS) && (fmt >= ARC_FMT_COUNT)))
        return -SGX_EINVAL;
    if ((!rbfs_writable(ao)))
        return -SGX_EROFS;
    arc_tick_t t = {cb};
    room_begin();
    const int r = arcfw_file((op == SGX_ARC_COMPRESS),
                             ((fmt == SGX_ARC_AUTO) ? -1 : (int)fmt), level, ai,
                             ao, arc_tick_cb, (&t));
    room_end();
    return arc_err(r);
}
typedef struct {
    sgx_arc_entry_t *v;
    unsigned max, n;
} arc_list_t;
static int arc_list_cb(void *u, const arcfw_entry_t *e) {
    arc_list_t *l = (arc_list_t *)u;
    if ((l->n < l->max)) {
        sgx_arc_entry_t *x = (&l->v[l->n]);
        memcpy(x->name, e->name, sizeof x->name);
        x->size = e->size;
        x->csize = e->csize;
        x->mtime = e->mtime;
        x->crc = e->crc;
        x->method = e->method;
        x->attr = (uint8_t)(e->attr | (e->is_dir ? SGX_ATTR_DIR : 0u));
        x->is_dir = e->is_dir;
        x->truncated = e->truncated;
    }
    l->n++;
    return ((a_stop_requested() ? ARC_ECANCEL : 0));
}
static int a_arc_list(const char *archive, sgx_arc_entry_t *ents, unsigned max,
                      unsigned *total) {
    char abs[260];
    if (((!path_of(archive, abs, sizeof abs)) || ((!ents) && max)))
        return -SGX_EINVAL;
    arc_list_t l = {ents, max, 0};
    room_begin();
    const int r = arcfw_list(abs, arc_list_cb, (&l));
    room_end();
    if (total)
        *total = l.n;
    return arc_err(r);
}
static int a_arc_extract(const char *archive, const char *dest,
                         const char *only, unsigned flags,
                         const sgx_arc_cb_t *cb, unsigned *files) {
    char abs[260], ad[260];
    if (((!path_of(archive, abs, sizeof abs)) ||
         (!path_of((dest ? dest : "."), ad, sizeof ad))))
        return -SGX_EINVAL;
    if ((!rbfs_writable(ad)))
        return -SGX_EROFS;
    arc_tick_t t = {cb};
    room_begin();
    const int r = arcfw_extract(abs, ad, ((only && (*only)) ? only : NULL),
                                ((flags & SGX_ARC_X_FLAT) ? ARCFW_X_FLAT : 0u),
                                arc_tick_cb, (&t), files);
    room_end();
    return arc_err(r);
}
static int a_arc_create(const char *archive, unsigned kind, unsigned method,
                        int level, const char *const *paths, unsigned n,
                        const sgx_arc_cb_t *cb, unsigned *items) {
    char abs[260];
    if (((((!path_of(archive, abs, sizeof abs)) || (!paths)) || (!n)) ||
         (n > 256u)))
        return -SGX_EINVAL;
    int k = (int)kind;
    arc_fmt_t m = (arc_fmt_t)method;
    if ((kind == SGX_ARC_AUTO)) {
        if ((!arcfw_kind_of(abs, (&k), (&m))))
            return -SGX_EINVAL;
        if (((method != SGX_ARC_AUTO) && (k == ARC_KIND_ZIP)))
            m = (arc_fmt_t)method;
    } else if ((((kind != SGX_ARC_ZIP) && (kind != SGX_ARC_7Z)) &&
                (kind != SGX_ARC_TAR)))
        return -SGX_EINVAL;
    if ((k == ARC_KIND_7Z))
        m = ARC_LZMA;
    if ((m >= ARC_FMT_COUNT))
        return -SGX_EINVAL;
    if ((((((k == ARC_KIND_ZIP) && (m != ARC_STORE)) && (m != ARC_DEFLATE)) &&
          (m != ARC_BZIP2)) &&
         (m != ARC_LZMA)))
        return -SGX_EINVAL;
    if ((!rbfs_writable(abs)))
        return -SGX_EROFS;
    // パスは絶対に直して PSRAM に並べる（256 個 x 260 バイト = 65KB はスタックに置けない）
    char (*ap)[260] =
        (char (*)[260])pmem_alloc((n * 260u), 4, VMEM_PLANE, "sgx arc paths");
    const char **pp = (const char **)pmem_alloc((n * sizeof(char *)), 4,
                                                VMEM_PLANE, "sgx arc paths");
    if (((!ap) || (!pp))) {
        if (ap)
            pmem_free(ap);
        if (pp)
            pmem_free(pp);
        return -SGX_ENOMEM;
    }
    int r = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        if (((!paths[i]) || (!path_of(paths[i], ap[i], 260u)))) {
            r = -SGX_EINVAL;
            break;
        }
        pp[i] = ap[i];
    }
    if ((!r)) {
        arc_tick_t t = {cb};
        room_begin();
        r = arc_err(
            arcfw_create(abs, k, m, level, pp, n, arc_tick_cb, (&t), items));
        room_end();
    }
    pmem_free(ap);
    pmem_free(pp);
    return r;
}
static const char *a_arc_why(void) {
    return arcfw_last_why();
}
static int a_music_pcm_open(const char *path, uint32_t *frames,
                            uint32_t *rate) { // ABI 5.7
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return -SGX_EINVAL;
    return ((music_pcm_open(abs, frames, rate) ? -SGX_EIO : 0));
}
static int a_music_pcm_read(int16_t *stereo, unsigned frames) {
    return music_pcm_read(stereo, frames);
}
static void a_music_pcm_close(void) {
    music_pcm_close();
}

// ---- IME（5.9、2026-11-15）: ファイラーの IME と候補の窓をそのまま使う。窓の描く先はプログラムの端末の写し ----
static void io_put(unsigned c, unsigned r, uint32_t cp, uint32_t a) {
    char b[4];
    const unsigned n = utf8_put(cp, b);
    (void)rbterm_put_at(c, r, b, n, a);
}
static unsigned io_puts(unsigned c, unsigned r, const char *s, unsigned max,
                        uint32_t a) {
    unsigned used = 0;
    while ((*s)) {
        const char *q = s;
        const uint8_t b8 = (uint8_t)(*(q++));
        const unsigned l =
            (((b8 < 0x80) ? 1u
                          : (((b8 & 0xE0) == 0xC0)
                                 ? 2u
                                 : (((b8 & 0xF0) == 0xE0) ? 3u : 4u))));
        uint32_t cp =
            (((l == 1u)
                  ? b8
                  : ((l == 2u) ? (b8 & 0x1Fu)
                               : ((l == 3u) ? (b8 & 0x0Fu) : (b8 & 0x07u)))));
        for (unsigned i = 1; ((i < l) && (((uint8_t)(*q) & 0xC0u) == 0x80u));
             (i++))
            cp = (((cp << 6) | ((uint8_t)(*(q++)) & 0x3Fu)));
        const unsigned w = text_cell_width(cp);
        if (((used + w) > max))
            break;
        (void)rbterm_put_at((c + used), r, s, (unsigned)(q - s), a);
        used += w;
        s = q;
    }
    return used;
}
static void io_add(unsigned x, unsigned y, uint32_t bit) {
    uint16_t code;
    uint32_t a;
    if (rbterm_cell(x, y, (&code), (&a)))
        (void)rbterm_set_cell_attr(x, y, (a | bit));
}
static void io_frame(unsigned x, unsigned y, unsigned w, unsigned h) {
    if (((!w) || (!h)))
        return;
    for (unsigned k = 0; (k < w); (k++)) {
        io_add((x + k), y, TATTR_OVER);
        io_add((x + k), ((y + h) - 1u), TATTR_UNDER);
    }
    for (unsigned r = 0; (r < h); (r++)) {
        io_add(x, (y + r), TATTR_LEFT_LINE);
        io_add(((x + w) - 1u), (y + r), TATTR_RIGHT_LINE);
    }
}
static unsigned io_rows(void) {
    return rbterm_rows();
}
static const imecand_out_t ime_out = {io_put, io_puts, io_frame, io_rows};

static int a_ime_key(int key, char *commit, unsigned n) {
    if (((!commit) || (!n)))
        return 0;
    commit[0] = 0;
    key &= 0xFFFF;
    if ((key == SGX_KEY_IME)) {
        if ((ime_mode() == IME_OFF))
            ime_set_mode(IME_HIRA);
        else {
            ime_flush(commit, n);
            ime_set_mode(IME_OFF);
            imecand_reset();
        }
        return 1;
    }
    if ((ime_mode() == IME_OFF))
        return 0;
    imecand_set_out((&ime_out));
    // Shift+← / → は sgx_ime_key が修飾つきの形にして渡してくる（文節の右端を動かす。候補の窓が扱う）。
    // 候補の窓が使わなかったキーは、修飾の印を外して IME へ渡す（2026-12-04、監査 M7）
    if (imecand_key(key))
        return 1; // 候補の窓が先に見る（ファイラーと同じ）
    const bool used = ime_key((key & (~KEY_MODS)), commit, n);
    return (((used || commit[0]) ? 1 : 0));
}
static bool a_ime_on(void) {
    return ((ime_mode() != IME_OFF));
}
static bool a_ime_composing(void) {
    return (((ime_mode() != IME_OFF) && ime_composing()));
}
static unsigned a_ime_draw(unsigned col, unsigned row, unsigned max,
                           uint32_t attr) {
    if ((!a_ime_composing()))
        return 0;
    imecand_set_out((&ime_out));
    imecand_sync(); // 変換した直後は先頭の文節を選ぶ
    unsigned anchor = col;
    const unsigned used =
        imecand_inline(col, row, ime_preedit(), max, attr, (&anchor));
    unsigned x, y, w, h;
    imecand_draw(anchor, row, (&x), (&y), (&w), (&h));
    return used;
}
static const char *a_ime_state(void) {
    return ime_state_label();
}
// 5.30: アプリが自分で候補を描くための口（モード 2 の FB 用）
static int a_ime_candidate_count(void) {
    return ime_candidate_count();
}
static const char *a_ime_candidate(int index) {
    return ime_candidate(index);
}
static int a_ime_selected_candidate(void) {
    return ime_selected_candidate();
}
static int a_ime_select_candidate(int index) {
    return ime_select_candidate(index);
}
static bool a_ime_converting(void) {
    return ime_converting();
}
static const char *a_ime_preedit(void) {
    return ime_preedit();
}
// 5.35: 文節と、キーが動かしている候補の窓の並び（imecand と同じ）
static int a_ime_bunsetsu_count(void) {
    return (((ime_converting() && (!ime_predicting())) ? ime_bunsetsu_count()
                                                       : 0));
}
static int a_ime_bunsetsu_selected(void) {
    return (((a_ime_bunsetsu_count() > 0) ? ime_bunsetsu_selected() : -1));
}
static const char *a_ime_bunsetsu_text(int index) {
    if (((index < 0) || (index >= a_ime_bunsetsu_count())))
        return NULL;
    return ime_bunsetsu_text(index);
}
static int a_ime_view_count(void) {
    return imecand_view_count();
}
static const char *a_ime_view_item(int index) {
    return imecand_view_item(index);
}
static int a_ime_view_selected(void) {
    return imecand_view_selected();
}
static int a_ime_view_select(int index) {
    return imecand_view_select(index);
}
static int a_ime_view_window(void) {
    return imecand_view_window();
}
// ---- 表計算のマクロ（5.10、2026-11-15）----
// 言語はシェルの子と同じ口で走らせる（Ruby: rb_child_open_ex、Python: py_open_child_ex、BASIC: sgx_spawn_builtin）。
// そうすると言語の exit / END は子だけを終わらせ、出力は sink（mc_out）に来る。呼び手（SGCALC のタスク）は終わるまで待つ。
// シートへはコールバック（sgx_macro_sheet_t）で触る。コールバックの間は cur_prog が呼び手を返す（上の MC）
int sgbasic_builtin_main(const void *api, int argc,
                         char **argv); // src/basic/fw/sgb_fw.c
static void reap(void); // 下で（終わったタスク・プログラムの後片づけ）
static void mc_out(const char *s, unsigned n, bool is_err, void *user) {
    (void)user;
    if (is_err) {
        if ((MC.err && (MC.errn > 1u))) {
            for (unsigned i = 0; ((i < n) && ((MC.errlen + 1u) < MC.errn));
                 (i++))
                MC.err[(MC.errlen++)] = s[i];
            MC.err[MC.errlen] = 0;
        }
    } else {
        for (
            unsigned i = 0; (i < n);
            (i++)) { // stdout は最後の行だけ覚える（BASIC の誤りは stdout に出る）
            if ((s[i] == '\n')) {
                MC.line_done = true;
                continue;
            }
            if ((s[i] == '\r'))
                continue;
            if (MC.line_done) {
                MC.lastlen = 0;
                MC.line_done = false;
            }
            if (((MC.lastlen + 1u) < sizeof MC.last)) {
                MC.last[(MC.lastlen++)] = s[i];
                MC.last[MC.lastlen] = 0;
            }
        }
    }
    printf("%s%.*s", (is_err ? "[macro!] " : "[macro] "), (int)n, s);
}
static int mc_in(unsigned char *buf, unsigned max, void *user) {
    (void)buf;
    (void)max;
    (void)user;
    return 0;
} // 標準入力は空
bool sgx_macro_active(void) {
    return MC.active;
}
const char *sgx_macro_source(void) {
    return ((MC.active ? MC.src : NULL));
}
static bool mc_ok(int row, int col) {
    return ((((((MC.active && MC.sh) && (row >= 0)) && (col >= 0)) &&
              (row < MC.sh->max_rows)) &&
             (col < MC.sh->max_cols)));
}
#define MC_CB(call)                                                            \
    do {                                                                       \
        MC.in_cb = true;                                                       \
        const int r_ = (call);                                                 \
        MC.in_cb = false;                                                      \
        return r_;                                                             \
    } while (0)
int sgx_macro_get(int row, int col, sgx_macro_value_t *o) {
    if ((((!o) || (!mc_ok(row, col))) || (!MC.sh->get_cell)))
        return -SGX_EINVAL;
    memset(o, 0, sizeof *o);
    MC_CB(MC.sh->get_cell(MC.sh->user, row, col, o));
}
int sgx_macro_set_number(int row, int col, double v) {
    if (((!mc_ok(row, col)) || (!MC.sh->set_number)))
        return -SGX_EINVAL;
    MC_CB(MC.sh->set_number(MC.sh->user, row, col, v));
}
int sgx_macro_set_text(int row, int col, const char *t) {
    if (((!mc_ok(row, col)) || (!MC.sh->set_text)))
        return -SGX_EINVAL;
    MC_CB(MC.sh->set_text(MC.sh->user, row, col, (t ? t : "")));
}
int sgx_macro_set_formula(int row, int col, const char *f) {
    if (((!mc_ok(row, col)) || (!MC.sh->set_formula)))
        return -SGX_EINVAL;
    MC_CB(MC.sh->set_formula(MC.sh->user, row, col, (f ? f : "")));
}
int sgx_macro_clear(int row, int col) {
    if (((!mc_ok(row, col)) || (!MC.sh->clear_cell)))
        return -SGX_EINVAL;
    MC_CB(MC.sh->clear_cell(MC.sh->user, row, col));
}
int sgx_macro_set(int row, int col, const char *v) {
    if (((!v) || (!(*v))))
        return sgx_macro_clear(row, col);
    return (((v[0] == '=') ? sgx_macro_set_formula(row, col, v)
                           : sgx_macro_set_text(row, col, v)));
}
int sgx_macro_formula(int row, int col, char *out, uint32_t n) {
    if (((((!out) || (!n)) || (!mc_ok(row, col))) || (!MC.sh->get_formula)))
        return -SGX_EINVAL;
    out[0] = 0;
    MC_CB(MC.sh->get_formula(MC.sh->user, row, col, out, n));
}
int sgx_macro_bounds(int *r0, int *c0, int *r1, int *c1) {
    if ((((((((!MC.active) || (!MC.sh)) || (!MC.sh->bounds)) || (!r0)) ||
           (!c0)) ||
          (!r1)) ||
         (!c1)))
        return -SGX_EINVAL;
    MC_CB(MC.sh->bounds(MC.sh->user, r0, c0, r1, c1));
}
void sgx_macro_recalc(void) {
    if (((MC.active && MC.sh) && MC.sh->recalc)) {
        MC.in_cb = true;
        MC.sh->recalc(MC.sh->user);
        MC.in_cb = false;
    }
}
const char *sgx_macro_name(void) {
    if ((((!MC.active) || (!MC.sh)) || (!MC.sh->name)))
        return "";
    MC.in_cb = true;
    const char *n = MC.sh->name(MC.sh->user);
    MC.in_cb = false;
    return ((n ? n : ""));
}
int sgx_macro_parse_ref(const char *ref, int *row, int *col) {
    if ((((!ref) || (!row)) || (!col)))
        return -SGX_EINVAL;
    const char *p = ref;
    while (((*p) == ' '))
        p++;
    if (((*p) == '$'))
        p++;
    int c = 0, nl = 0;
    while (((((*p) >= 'A') && ((*p) <= 'Z')) ||
            (((*p) >= 'a') && ((*p) <= 'z')))) {
        c = (((c * 26) + ((((*p) | 0x20) - 'a') + 1)));
        p++;
        if (((++nl) > 3))
            return -SGX_EINVAL;
    }
    if ((!nl))
        return -SGX_EINVAL;
    if (((*p) == '$'))
        p++;
    int r = 0, nd = 0;
    while ((((*p) >= '0') && ((*p) <= '9'))) {
        r = (((r * 10) + ((*p) - '0')));
        p++;
        if (((++nd) > 7))
            return -SGX_EINVAL;
    }
    while (((*p) == ' '))
        p++;
    if ((((!nd) || (r < 1)) || (*p)))
        return -SGX_EINVAL;
    const int mr = ((MC.sh ? MC.sh->max_rows : (1 << 20))),
              mcl = ((MC.sh ? MC.sh->max_cols : (1 << 14)));
    if (((r > mr) || (c > mcl)))
        return -SGX_EINVAL;
    *row = ((r - 1));
    *col = ((c - 1));
    return 0;
}
void sgx_macro_ref_name(int row, int col, char *out, unsigned n) {
    char b[8];
    int k = 0, c = ((col + 1));
    while (((c > 0) && (k < 7))) {
        b[(k++)] = (char)('A' + ((c - 1) % 26));
        c = (((c - 1) / 26));
    }
    char name[8];
    for (int i = 0; (i < k); (i++))
        name[i] = b[((k - 1) - i)];
    name[k] = 0;
    snprintf(out, n, "%s%d", name, (row + 1));
}
const char *sgx_macro_strerror(int e) {
    switch (((e < 0) ? (-e) : e)) {
    case SGX_EINVAL:
        return "bad cell reference or value";
    case SGX_ENOMEM:
        return "not enough memory";
    case SGX_EBUSY:
        return "a macro is running";
    default:
        return "error";
    }
}
static int mc_wait(bool (*alive)(void), void (*stop)(void)) {
    uint32_t stop_ms = 0;
    while (alive()) {
        if (((!stop_ms) && (rb_stop_requested() || (P && P->stop_req)))) {
            stop();
            stop_ms = (((time_us_32() / 1000u) | 1u));
        }
        (void)mb_sleep_us(2000);
    }
    return ((stop_ms ? 1 : 0));
}
static int mc_rb_id = -1;
static bool mc_rb_alive(void) {
    return (((mc_rb_id >= 0) && rb_child_active(mc_rb_id)));
}
static void mc_rb_stop(void) {
    if ((mc_rb_id >= 0))
        rb_child_stop(mc_rb_id);
}
static int mc_py_id = -1;
static bool mc_py_alive(void) {
    return (((mc_py_id >= 0) && py_child_active(mc_py_id)));
}
static void mc_py_stop(void) {
    if ((mc_py_id >= 0))
        py_child_stop(mc_py_id);
}

// ---- 5.11（2026-11-16）: どこから走ったか・進み具合の窓 ----
static unsigned a_run_context(void) {
    const sgx_prog_t *g = P;
    if ((!g))
        return SGX_RUN_FILER;
    if (g->has_sink)
        return SGX_RUN_PIPE; // シェルの背景・パイプの段
    if (g->keep)
        return SGX_RUN_SHELL; // シェルの前景の子
    // ほかのプログラムが spawn したサブタスク。親がファイラーの上の窓（コンテキストメニューの !）で走っているなら、サブタスクも窓に出す
    // （2026-11-22、ユーザー指示: sidplay が走らせる wav2mp3 の進み具合が、端末の 1 行の形で見えなかった）
    if ((g->id != 0))
        return ((rb_popup() ? SGX_RUN_POPUP : SGX_RUN_CHILD));
    return ((rb_popup() ? SGX_RUN_POPUP : SGX_RUN_FILER));
}
#define PB_X 4u
#define PB_Y 9u
#define PB_W 72u
#define PB_H 10u
#define PB_BOX TATTR(15, 1)
#define PB_BAR_ON TATTR(0, 13)
#define PB_BAR_OFF TATTR(7, 0)
#define PB_WARN TATTR(15, 4)
static void pb_put(unsigned x, unsigned y, const char *s, unsigned w,
                   uint32_t a) { // 幅 w で切る（UTF-8）
    unsigned used = 0;
    while ((*s)) {
        const uint8_t c = (uint8_t)(*s);
        const unsigned nb =
            (((c < 0x80)
                  ? 1u
                  : (((c & 0xE0) == 0xC0) ? 2u
                                          : (((c & 0xF0) == 0xE0) ? 3u : 4u))));
        uint32_t cp = ((
            (nb == 1u)
                ? c
                : (uint32_t)(c & ((nb == 2u) ? 0x1Fu
                                             : ((nb == 3u) ? 0x0Fu : 0x07u)))));
        unsigned actual = 1u;
        for (unsigned k = 1; ((k < nb) && s[k]); (k++)) {
            cp = (((cp << 6) | ((uint8_t)s[k] & 0x3Fu)));
            actual++;
        }
        const unsigned cw = (((cp < 0x80u) ? 1u : text_cell_width(cp)));
        if (((used + cw) > w))
            break;
        used += rbterm_put_at((x + used), y, s, actual, a);
        s += actual;
    }
}
static void pb_frame_add(unsigned x, unsigned y, uint32_t bit) {
    uint16_t c;
    uint32_t a;
    if (rbterm_cell(x, y, (&c), (&a)))
        (void)rbterm_set_cell_attr(x, y, (a | bit));
}
static void pb_time(char *o, unsigned n, uint32_t sec) {
    const unsigned h = ((sec / 3600u)), m = (((sec / 60u) % 60u)),
                   s2 = ((sec % 60u));
    if (h)
        snprintf(o, n, "%u:%02u:%02u", h, m, s2);
    else
        snprintf(o, n, "%u:%02u", m, s2);
}
static void pb_size(char *o, unsigned n, uint64_t b) {
    if ((b >= (1024u * 1024u)))
        snprintf(o, n, "%lu.%lu MB", (unsigned long)(b >> 20),
                 (unsigned long)(((b & 0xFFFFFu) * 10u) >> 20));
    else
        snprintf(o, n, "%lu KB", (unsigned long)((b + 1023u) >> 10));
}
static void a_progress_box(const sgx_progress_t *p) {
    for (unsigned r = 0; (r < PB_H); (r++))
        for (unsigned k = 0; (k < PB_W); (k++))
            rbterm_put_at((PB_X + k), (PB_Y + r), " ", 1,
                          (p ? PB_BOX : TATTR_CLEAR));
    if ((!p))
        return;
    char l[TEXT_COLS * 3], a[24], b[24];
    snprintf(l, sizeof l, " %s", (p->title ? p->title : ""));
    pb_put(PB_X, PB_Y, l, PB_W, (PB_BOX | TATTR_BOLD));
    if (p->file) {
        snprintf(l, sizeof l, " %s", p->file);
        pb_put(PB_X, (PB_Y + 1u), l, PB_W, PB_BOX);
    }
    const unsigned bx = ((PB_X + 2u)), bw = ((PB_W - 4u));
    const bool fin =
        (((p->flags & ((SGX_PB_DONE | SGX_PB_FAILED) | SGX_PB_CANCELED)) != 0));
    unsigned pct =
        (((p->pct < 0) ? 0u : ((p->pct > 100) ? 100u : (unsigned)p->pct)));
    if ((p->flags & SGX_PB_DONE))
        pct = 100;
    for (unsigned k = 0; (k < bw); (k++))
        rbterm_put_at((bx + k), (PB_Y + 3u), " ", 1,
                      ((((k * 100u) / bw) < pct) ? PB_BAR_ON : PB_BAR_OFF));
    pb_time(a, sizeof a, p->elapsed_s);
    if (fin) {
        const char *t =
            (((p->flags & SGX_PB_FAILED)
                  ? L("失敗しました")
                  : ((p->flags & SGX_PB_CANCELED) ? L("中止しました")
                                                  : L("終了しました"))));
        unsigned tw = 0;
        for (const char *q = t; (*q); (q++))
            if ((((uint8_t)(*q) & 0xC0u) != 0x80u))
                tw += ((((uint8_t)(*q) < 0x80u) ? 1u : 2u));
        pb_put((bx + ((bw > tw) ? ((bw - tw) / 2u) : 0u)), (PB_Y + 3u), t, bw,
               ((p->flags & SGX_PB_FAILED) ? PB_WARN : PB_BAR_ON));
        if ((p->out_bytes &&
             (!(p->flags & (SGX_PB_FAILED | SGX_PB_CANCELED))))) {
            pb_size(b, sizeof b, p->out_bytes);
            snprintf(l, sizeof l, L(" 合計 %s   出力 %s"), a, b);
        } else
            snprintf(l, sizeof l, L(" 合計 %s"), a);
        pb_put(PB_X, (PB_Y + 4u), l, PB_W, PB_BOX);
        if (((p->flags & SGX_PB_FAILED) && p->error)) {
            snprintf(l, sizeof l, "  %s", p->error);
            pb_put(PB_X, (PB_Y + 5u), l, PB_W, PB_BOX);
            if ((strlen(p->error) > (PB_W - 4u)))
                pb_put((PB_X + 2u), (PB_Y + 6u), (p->error + (PB_W - 4u)),
                       (PB_W - 4u), PB_BOX);
        }
        pb_put(PB_X, (PB_Y + 8u), L(" 何かキーを押すと閉じます"), PB_W, PB_BOX);
    } else {
        if ((p->flags &
             SGX_PB_PREPARING)) { // 5.16: 準備中（長く待つ間も、テキスト面のブリンクで動いて見える。2026-11-22 ユーザー指示）
            const char *t = L("準　備　中　．．．");
            unsigned tw = 0;
            for (const char *q = t; (*q); (q++))
                if ((((uint8_t)(*q) & 0xC0u) != 0x80u))
                    tw += ((((uint8_t)(*q) < 0x80u) ? 1u : 2u));
            pb_put((bx + ((bw > tw) ? ((bw - tw) / 2u) : 0u)), (PB_Y + 3u), t,
                   bw, ((TATTR(15, 0) | TATTR_BLINK) | TATTR_BOLD));
        }
        unsigned n =
            (((p->pct < 0) ? (unsigned)snprintf(l, sizeof l, L(" 経過 %s"), a)
                           : (unsigned)snprintf(l, sizeof l,
                                                L(" %u%%   経過 %s"), pct, a)));
        if (((p->left_s >= 0) && (n < sizeof l))) {
            pb_time(b, sizeof b, (uint32_t)p->left_s);
            n += (unsigned)snprintf((l + n), (sizeof l - n), L("   残り 約 %s"),
                                    b);
        }
        if (((p->out_bytes || p->out_total) &&
             (n <
              sizeof l))) { // 書く前でも見込みの大きさを出す（「出力 0 KB / 3.6 MB」。2026-11-22）
            pb_size(b, sizeof b, p->out_bytes);
            n +=
                (unsigned)snprintf((l + n), (sizeof l - n), L("   出力 %s"), b);
            if ((p->out_total && (n < sizeof l))) {
                pb_size(a, sizeof a, p->out_total);
                (void)snprintf((l + n), (sizeof l - n), " / %s", a);
            }
        }
        pb_put(PB_X, (PB_Y + 4u), l, PB_W, PB_BOX);
        if (p->stage) {
            snprintf(l, sizeof l, "  %s", p->stage);
            pb_put(PB_X, (PB_Y + 5u), l, PB_W, PB_BOX);
        }
        pb_put(PB_X, (PB_Y + 8u),
               ((p->flags & SGX_PB_STOPPING)
                    ? L(" 止めています...")
                    : L(" ESC: 止める（半端なファイルは消します）")),
               PB_W, PB_BOX);
    }
    for (unsigned k = 0; (k < PB_W); (k++)) {
        pb_frame_add((PB_X + k), PB_Y, TATTR_OVER);
        pb_frame_add((PB_X + k), ((PB_Y + PB_H) - 1u), TATTR_UNDER);
    }
    for (unsigned r = 0; (r < PB_H); (r++)) {
        pb_frame_add(PB_X, (PB_Y + r), TATTR_LEFT_LINE);
        pb_frame_add(((PB_X + PB_W) - 1u), (PB_Y + r), TATTR_RIGHT_LINE);
    }
}

static int a_macro_run(unsigned lang, const char *code, uint32_t len,
                       const sgx_macro_sheet_t *sh, char *err, uint32_t errn) {
    if ((err && errn))
        err[0] = 0;
    if (((((!code) || (!sh)) || (sh->size < sizeof(sgx_macro_sheet_t))) ||
         (!len)))
        return -SGX_EINVAL;
    if (MC.active)
        return -SGX_EBUSY;
    if ((((lang != SGX_MACRO_RUBY) && (lang != SGX_MACRO_PYTHON)) &&
         (lang != SGX_MACRO_BASIC)))
        return -SGX_ENOTSUP;
    usb_lock();
    char *src = pmem_alloc((len + 1u), 4, VMEM_HEAP_HIGH, "macro source");
    usb_unlock();
    if ((!src))
        return -SGX_ENOMEM;
    memcpy(src, code, len);
    src[len] = 0;
    MC.owner = P;
    MC.sh = sh;
    MC.child = -1;
    MC.src = src;
    MC.err = err;
    MC.errn = errn;
    MC.errlen = 0;
    MC.lastlen = 0;
    MC.last[0] = 0;
    MC.line_done = false;
    MC.in_cb = false;
    MC.active = true;
    // 走らせる間は FB の取得を止める（2026-11-15）。言語の子の後片づけ（Python はヒープ 512KB のキャッシュの行を捨てる）が
    // アプリ時間に重なり、モード 3 の FB を出したままだと表示が間に合わず、表示経路の作り直しが 2 回起きて画面の字が消えた
    const bool fb_was = vga_fb_visible();
    if (fb_was)
        vga_set_fb_visible(false);
    const rbterm_sink_t sk = {mc_out, mc_in, NULL};
    const char *why = NULL;
    int code_rc = 0, rc = 0;
    const uint32_t t0 = time_us_32();
    if ((lang == SGX_MACRO_RUBY)) {
        const char *av[1] = {"macro"};
        rb_child_opts_t o = {.text = src,
                             .text_len = len,
                             .name = "macro",
                             .argv = av,
                             .argc = 1,
                             .sink = (&sk)};
        mc_rb_id = rb_child_open_ex((&o), (&why));
        if ((mc_rb_id < 0))
            rc = -SGX_ENOMEM;
        else {
            (void)mc_wait(mc_rb_alive, mc_rb_stop);
            code_rc = rb_child_code(mc_rb_id);
            rb_child_release(mc_rb_id);
            mc_rb_id = -1;
        }
    } else if ((lang == SGX_MACRO_PYTHON)) {
        const char *av[1] = {"macro"};
        py_child_opts_t o = {.text = src,
                             .text_len = len,
                             .name = "macro",
                             .argv = av,
                             .argc = 1,
                             .sink = (&sk)};
        mc_py_id = py_open_child_ex((&o), (&why));
        if ((mc_py_id < 0))
            rc = -SGX_ENOMEM;
        else {
            (void)mc_wait(mc_py_alive, mc_py_stop);
            code_rc = py_child_code(mc_py_id);
            py_child_release(mc_py_id);
            mc_py_id = -1;
        }
    } else {
        const char *av[2] = {
            "-q", "--macro"}; // argv[0] は prog_new が入れる（置き場の名前）
        const int id =
            sgx_spawn_builtin(sgbasic_builtin_main, "macro", (256u * 1024u), 0,
                              "MACRO", (P ? P->dir : ""), 2, av, (&sk));
        if ((id < 0)) {
            rc = id;
            why = "could not start SG BASIC";
        } else {
            MC.child = id;
            uint32_t stop_ms = 0;
            while (sgx_prog_alive(id)) {
                // ESC: SGCALC は ESC をキーとして受ける（SGX_F_ESC_KEY）ので、呼び手のキーの環へ入る。待つ間はそれを見て BASIC を止める
                const int key = rbm_key(false);
                const bool esc =
                    (((key >= 0) && ((key & 0x7FFF) == SGX_KEY_ESC)));
                if (((!stop_ms) && ((esc || rb_stop_requested()) ||
                                    (MC.owner && MC.owner->stop_req)))) {
                    sgx_prog_stop(id);
                    stop_ms = (((time_us_32() / 1000u) | 1u));
                }
                if ((stop_ms && (((time_us_32() / 1000u) - stop_ms) > 2000u))) {
                    sgx_prog_force_stop(id);
                    stop_ms = (((time_us_32() / 1000u) | 1u));
                }
                (void)mb_sleep_us(2000);
            }
            code_rc = sgx_prog_code(id);
            sgx_prog_release(id);
            for (unsigned w = 0; ((w < 100u) && (!S->prog[id].cleaned));
                 (w++)) {
                reap();
                (void)mb_sleep_us(2000);
            } // 子の後片づけ（PSRAM を返す）まで待つ
            MC.child = -1;
        }
    }
    MC.active = false;
    MC.in_cb = false;
    MC.sh = NULL;
    if (fb_was)
        vga_set_fb_visible(true);
    rbterm_redraw_all(); // 端末の写し（呼び手の画面）を描き直す
    usb_lock();
    pmem_free(src);
    usb_unlock();
    MC.src = NULL;
    printf("[macro] lang %u: %lu bytes, exit %d, %lu ms\n", lang,
           (unsigned long)len, code_rc,
           (unsigned long)((time_us_32() - t0) / 1000u));
    if (rc) {
        if (((err && errn) && why))
            snprintf(err, errn, "%s", why);
        return rc;
    }
    if (code_rc) {
        if (((err && errn) && (!err[0])))
            snprintf(
                err, errn, "%s",
                (MC.lastlen ? MC.last : "the macro stopped with an error"));
        // SG BASIC の誤りは「?SN ERROR IN 30」（stderr。--macro の行は 10 刻み）: マクロの何行目かを添える
        const char *in =
            (((err && (lang == SGX_MACRO_BASIC)) ? strstr(err, " IN ") : NULL));
        if (in) {
            const int ln = atoi((in + 4));
            size_t l = strlen(err);
            while ((l && (((err[(l - 1)] == '\n') || (err[(l - 1)] == '\r')) ||
                          (err[(l - 1)] == ' '))))
                err[(--l)] = 0;
            if (((ln >= 10) && ((l + 16u) < errn)))
                snprintf((err + l), (errn - l), " (line %d)", (ln / 10));
        }
        return -SGX_EMACRO;
    }
    if ((err && errn))
        err[0] = 0; // 正しく終わったときは警告の文を返さない
    return 0;
}

// ---- ファームの中の行の読み手（Ruby の gets・REPL、MicroPython の readline）の IME（2026-11-15）----
// 打つ行を描き直さない読み手のために、窓の下の端末の写しを控えてから描き、次に描く前・終わったときに戻す
#define IME_SV_ROWS RBTERM_RING
typedef struct {
    unsigned rows;
    uint16_t ch[IME_SV_ROWS][TEXT_COLS];
    uint32_t at[IME_SV_ROWS][TEXT_COLS];
} ime_save_t;
static ime_save_t *ime_sv;
void sgx_ime_undraw(void) {
    if (((!ime_sv) || (!ime_sv->rows)))
        return;
    for (unsigned y = 0; (y < ime_sv->rows); (y++))
        for (unsigned x = 0; (x < TEXT_COLS); (x++))
            (void)rbterm_set_cell_raw(x, y, ime_sv->ch[y][x], ime_sv->at[y][x]);
    ime_sv->rows = 0;
}
int sgx_ime_key(int key, char *commit, unsigned n) {
    if (((((key == SGX_KEY_LEFT) || (key == SGX_KEY_RIGHT)) &&
          ime_composing()) &&
         usbkbd_key_down(0x100)))
        key |= KEY_MOD_SHIFT; // 文節の伸び縮み
    return a_ime_key(key, commit, n);
}
bool sgx_ime_on(void) {
    return a_ime_on();
}
bool sgx_ime_composing(void) {
    return a_ime_composing();
}
void sgx_ime_draw_saved(uint32_t attr) {
    sgx_ime_undraw();
    if ((!a_ime_composing()))
        return;
    if ((!ime_sv))
        ime_sv = app_alloc_psram_any(sizeof *ime_sv, 4, "IME save-under");
    if ((!ime_sv))
        return;
    const unsigned rows =
        (((rbterm_rows() < IME_SV_ROWS) ? rbterm_rows() : IME_SV_ROWS));
    for (unsigned y = 0; (y < rows); (y++))
        for (unsigned x = 0; (x < TEXT_COLS); (x++)) {
            uint16_t c = ' ';
            uint32_t a = 0;
            (void)rbterm_cell(x, y, (&c), (&a));
            ime_sv->ch[y][x] = c;
            ime_sv->at[y][x] = a;
        }
    ime_sv->rows = rows;
    unsigned cx, cy;
    rbterm_ime_cursor((&cx), (&cy));
    if ((cx >= TEXT_COLS))
        cx = ((TEXT_COLS - 1u));
    (void)a_ime_draw(cx, cy, (TEXT_COLS - cx), attr);
}

static void a_ime_cancel(void) {
    ime_cancel();
    imecand_reset();
}
static int a_ra_write(sgx_file_t *f, uint32_t off, const void *src,
                      uint32_t len) {
    if ((((!f) || (!f->used)) || (!src)))
        return SGX_EINVAL;
    return (int)rbfs_ra_write((&f->ra), off, (const uint8_t *)src, len);
}
static void a_ra_close(sgx_file_t *f) {
    if ((f && f->used)) {
        rbfs_ra_close((&f->ra));
        f->used = false;
    }
}
static unsigned a_drives(sgx_drive_t *out, unsigned max) {
    unsigned n = 0;
    for (char c = 'A'; ((c <= 'Z') && (n < max)); (c++)) {
        filer_drive_t d;
        if ((!filer_drive_lookup(c, (&d))))
            continue;
        out[n].letter = c;
        out[n].type = d.type;
        out[n].ready = d.ready;
        n++;
    }
    return n;
}
static bool a_storage(int i, sgx_storage_t *o) {
    return rbm_msc(i, (rbm_msc_t *)(void *)o);
}
static void a_sys_info(sgx_sys_info_t *o) {
    rbm_sys_info((rbm_sys_info_t *)(void *)o);
}

// ---- メモリとタスクの一覧（ABI 3.1、2026-11-02）----
// sgsh のヒープとバックログ。sgsh が走っていなければ 0（sh_mem.c の変数は 0 で始まる）
extern uint32_t sh_mem_free_bytes(void);
extern uint32_t sh_mem_total_bytes(void);
extern unsigned term_backlog_lines(void);
static void a_mem_info(sgx_mem_info_t *o) {
    if ((!o))
        return;
    // 【2026-11-06】アリーナは vmem / pmem の入口のミューテックスで守るようになったので、ここで割り込みを止めない
    // （止めた中ではミューテックスが取れず、ほかのタスクが書き換えている途中の表を歩くことになる）。
    // app_mem・sgsh のヒープの数は表示用の目安（途中の値でも害はない）
    memset(o, 0, sizeof *o);
    o->sram_total = (uint32_t)vmem_arena_size();
    o->sram_free = (uint32_t)vmem_free_total();
    o->sram_largest = (uint32_t)vmem_free_largest();
    o->psram_total = (uint32_t)pmem_arena_size();
    o->psram_free = (uint32_t)pmem_free_total();
    o->psram_largest = (uint32_t)pmem_free_largest();
    o->app_count = app_mem_count();
    o->app_sram_bytes = (uint32_t)app_mem_bytes(false);
    o->app_psram_bytes = (uint32_t)app_mem_bytes(true);
    o->shell_heap_free = sh_mem_free_bytes();
    o->shell_heap_total = sh_mem_total_bytes();
    o->shell_backlog_lines = term_backlog_lines();
}
// ---- S: のクラスタ地図とデフラグ（ABI 3.2、2026-11-03）----
// Ruby の SystemDrive と同じ C の下回り（src/storage/sysdisk.c）。1 step = 4KB ブロック 1 つ。
static uint32_t a_sysdisk_clusters(void) {
    return sysdisk_clusters();
}
static uint32_t a_sysdisk_free_clusters(void) {
    return sysdisk_free_clusters();
}
static uint64_t a_sysdisk_free_bytes(void) {
    return sysdisk_free_bytes();
}
static bool a_sysdisk_cluster_map(uint8_t *out, unsigned max) {
    return sysdisk_cluster_map(out, max);
}
static bool a_sysdisk_defrag_start_dir(uint32_t *files, uint32_t *clusters,
                                       bool back) {
    sysdisk_work_live(true); // SGX の defrag は地図を描き続ける
    return sysdisk_defrag_start_dir(files, clusters, back);
}
static bool a_sysdisk_defrag_step(uint32_t *done, uint32_t *total,
                                  uint32_t *done_files, uint32_t *files,
                                  bool *finished) {
    return sysdisk_defrag_step(done, total, done_files, files, finished);
}
static bool a_sysdisk_enfrag_start(uint32_t *files, uint32_t *clusters) {
    sysdisk_work_live(true);
    return sysdisk_enfrag_start(files, clusters);
}
static bool a_sysdisk_enfrag_step(uint32_t *done, uint32_t *total,
                                  uint32_t *done_files, uint32_t *files,
                                  bool *finished) {
    return sysdisk_enfrag_step(done, total, done_files, files, finished);
}
static void a_sysdisk_enfrag_seed(uint32_t seed) {
    sysdisk_enfrag_seed(seed);
}
static bool a_sysdisk_zero_start(uint32_t *clusters) {
    sysdisk_work_live(true);
    return sysdisk_zero_start(clusters);
}
static bool a_sysdisk_zero_step(uint32_t *done, uint32_t *total,
                                bool *finished) {
    return sysdisk_zero_step(done, total, finished);
}
static bool a_sysdisk_work_active(void) {
    return sysdisk_work_active();
}
static void a_sysdisk_work_abort(void) {
    sysdisk_work_abort();
}

static void a_core_stat_sub(uint32_t *sub_pct_x10, uint32_t *sub_us) {
    rbm_core_stat_sub(sub_pct_x10, sub_us);
}
static void a_core_stat_wait(uint32_t *wait_pct_x10, uint32_t *wait_us) {
    rbm_core_stat_wait(wait_pct_x10, wait_us);
}

static unsigned a_task_info(sgx_task_info_t *out, unsigned max) {
    return rbm_task_info((rbm_task_info_t *)out, max);
}

// ---- タスクとプログラム（協調）----
static int wait_slices(int (*fn)(void *o, int64_t us), void *o,
                       uint32_t timeout_us) { // 止める頼みを見ながら待つ
    for (;;) {
        sgx_stop_point();
        const uint32_t n =
            ((((timeout_us == SGX_WAIT_FOREVER) || (timeout_us > STOP_SLICE_US))
                  ? STOP_SLICE_US
                  : timeout_us));
        if ((fn(o, n) == MB_OK))
            return 0;
        if ((timeout_us != SGX_WAIT_FOREVER)) {
            if ((timeout_us <= STOP_SLICE_US))
                return -1;
            timeout_us -= STOP_SLICE_US;
        }
    }
}
static sgx_task_t *a_task_create(void (*fn)(void *), void *arg, uint32_t stack,
                                 unsigned prio, bool sram, const char *name) {
    if ((get_core_num() == 0u))
        return NULL;
    sgx_prog_t *g = P;
    if (((!fn) || g->stop_req))
        return NULL;
    return task_new(g, fn, arg, (stack ? stack : 8192u), prio, sram, name,
                    false);
}
static sgx_task_t *a_task_create_core0(void (*fn)(void *), void *arg,
                                       uint32_t stack, bool sram,
                                       const char *name) {
    if ((get_core_num() == 0u))
        return NULL; // Core 1 上のタスクからのみ起動可
    sgx_prog_t *g = P;
    if (((!fn) || g->stop_req))
        return NULL;
    return task_new_core0(g, fn, arg, (stack ? stack : 8192u), sram, name);
}
static unsigned a_core_id(void) {
    return (unsigned)get_core_num();
}
static bool a_task_alive(sgx_task_t *t) {
    for (unsigned i = 0; (i < MAX_TASKS); (i++))
        if ((S->task[i] == t)) {
            if (((t->on_core0 && (!t->done)) && c0task_is_dead(t->c0)))
                t->done = true;
            return (!t->done);
        }
    return false; // 返した（終わって片づけた）
}
static int a_task_join(sgx_task_t *t, uint32_t timeout_us) {
    if ((get_core_num() == 0u))
        return -1;
    const uint64_t t0 = time_us_64();
    while (a_task_alive(t)) {
        sgx_stop_point();
        if (((timeout_us != SGX_WAIT_FOREVER) &&
             ((time_us_64() - t0) >= timeout_us)))
            return -1;
        (void)mb_sleep_us(1000);
    }
    return 0;
}
static void a_task_exit(void) {
    if ((get_core_num() == 0u)) {
        c0task_exit_self();
        return;
    }
    struct sgx_task *t = cur_task();
    if (t)
        longjmp(t->jb, 3);
}
static sgx_task_t *a_task_self(void) {
    return cur_task();
}
// 小さな部品の枠を取る（usb_lock の中）。塊が無ければ足す
static void *slab_take(void) {
    for (unsigned c = 0; (c < SLAB_MAX); (c++)) {
        if ((!S->slab[c])) {
            S->slab[c] = vmem_alloc((SLAB_SLOT * SLAB_SLOTS), 8,
                                    VMEM_PLANE_HIGH, "sgx sync");
            if ((!S->slab[c]))
                return NULL;
            S->slab_used[c] = 0;
        }
        if ((S->slab_used[c] == 0xFFFFFFFFu))
            continue;
        const unsigned k = (unsigned)__builtin_ctz((~S->slab_used[c]));
        S->slab_used[c] |= ((1u << k));
        return ((S->slab[c] + (k * SLAB_SLOT)));
    }
    return NULL;
}
static void slab_give(void *p) {
    for (unsigned c = 0; (c < SLAB_MAX); (c++)) {
        uint8_t *b = S->slab[c];
        if ((((!b) || ((uint8_t *)p < b)) ||
             ((uint8_t *)p >= (b + (SLAB_SLOT * SLAB_SLOTS)))))
            continue;
        S->slab_used[c] &= (~(1u << (((uint8_t *)p - b) / SLAB_SLOT)));
        if ((!S->slab_used[c])) {
            vmem_free(b);
            S->slab[c] = NULL;
        } // 空になった塊は返す
        return;
    }
}
static void *obj_new(uint8_t kind, uint32_t bytes) {
    const bool small = ((bytes <= SLAB_SLOT));
    usb_lock();
    unsigned slot = MAX_OBJS;
    for (unsigned i = 0; (i < MAX_OBJS); (i++))
        if ((!S->obj[i].p)) {
            slot = i;
            break;
        }
    if ((slot == MAX_OBJS)) {
        usb_unlock();
        return NULL;
    }
    void *p = ((small ? slab_take()
                      : vmem_alloc(bytes, 8, VMEM_PLANE_HIGH, "sgx sync")));
    if ((!p)) {
        usb_unlock();
        return NULL;
    }
    memset(p, 0, (small ? SLAB_SLOT : bytes));
    S->obj[slot] = (obj_t){kind, small, p, P};
    usb_unlock();
    return p;
}
static void obj_free(void *p) {
    for (unsigned i = 0; (i < MAX_OBJS); (i++))
        if ((S->obj[i].p == p)) {
            if (((S->obj[i].kind == OBJ_QUEUE) &&
                 ((struct sgx_queue *)p)->buf)) {
                usb_lock();
                pmem_free(uncached(((struct sgx_queue *)p)->buf));
                usb_unlock();
            }
            usb_lock();
            if (S->obj[i].slab)
                slab_give(p);
            else
                vmem_free(p);
            usb_unlock();
            S->obj[i].p = NULL;
            return;
        }
}
static sgx_mutex_t *a_mutex_new(void) {
    if ((get_core_num() == 0u))
        return NULL;
    struct sgx_mutex *m = obj_new(OBJ_MUTEX, sizeof *m);
    if (m)
        mb_mutex_init((&m->m), "sgx mutex");
    return m;
}
static int mutex_try(void *o, int64_t us) {
    return mb_mutex_lock((&((struct sgx_mutex *)o)->m), us);
}
static int a_mutex_lock(sgx_mutex_t *m, uint32_t us) {
    return (
        ((m && (get_core_num() != 0u)) ? wait_slices(mutex_try, m, us) : -1));
}
static void a_mutex_unlock(sgx_mutex_t *m) {
    if ((m && (get_core_num() != 0u)))
        (void)mb_mutex_unlock((&m->m));
}
static void a_mutex_free(sgx_mutex_t *m) {
    if ((m && (get_core_num() != 0u)))
        obj_free(m);
}
static sgx_sem_t *a_sem_new(uint32_t count, uint32_t max) {
    if ((get_core_num() == 0u))
        return NULL;
    struct sgx_sem *s = obj_new(OBJ_SEM, sizeof *s);
    if (s)
        mb_sem_init((&s->s), count, (max ? max : 0xFFFFFFFFu));
    return s;
}
static int sem_try(void *o, int64_t us) {
    return mb_sem_take((&((struct sgx_sem *)o)->s), us);
}
static int a_sem_take(sgx_sem_t *s, uint32_t us) {
    return (((s && (get_core_num() != 0u)) ? wait_slices(sem_try, s, us) : -1));
}
static void a_sem_give(sgx_sem_t *s) {
    if ((!s))
        return;
    if ((get_core_num() == 0u)) {
        c0task_sem_give((&s->s));
        return;
    }
    (void)mb_sem_give((&s->s));
}
static void a_sem_free(sgx_sem_t *s) {
    if ((s && (get_core_num() != 0u)))
        obj_free(s);
}
static sgx_queue_t *a_queue_new(uint32_t item, uint32_t cap) {
    if ((get_core_num() == 0u))
        return NULL;
    if ((((!item) || (!cap)) || (((uint64_t)item * cap) > (256u * 1024u))))
        return NULL;
    struct sgx_queue *q = obj_new(OBJ_QUEUE, sizeof *q);
    if ((!q))
        return NULL;
    usb_lock();
    uint8_t *u = pmem_alloc((item * cap), 8, VMEM_PLANE, "sgx queue");
    usb_unlock();
    if ((!u)) {
        obj_free(q);
        return NULL;
    }
    q->buf = cached(u);
    xip_cache_invalidate_range(xoff(q->buf), lines((item * cap)));
    mb_queue_init((&q->q), q->buf, item, cap);
    return q;
}
typedef struct {
    struct sgx_queue *q;
    const void *in;
    void *out;
} qop_t;
static int qsend_try(void *o, int64_t us) {
    qop_t *op = o;
    return mb_queue_send((&op->q->q), op->in, us);
}
static int qrecv_try(void *o, int64_t us) {
    qop_t *op = o;
    return mb_queue_recv((&op->q->q), op->out, us);
}
static int a_queue_send(sgx_queue_t *q, const void *item, uint32_t us) {
    qop_t op = {q, item, NULL};
    return (((q && (get_core_num() != 0u)) ? wait_slices(qsend_try, (&op), us)
                                           : -1));
}
static int a_queue_recv(sgx_queue_t *q, void *item, uint32_t us) {
    qop_t op = {q, NULL, item};
    return (((q && (get_core_num() != 0u)) ? wait_slices(qrecv_try, (&op), us)
                                           : -1));
}
static void a_queue_free(sgx_queue_t *q) {
    if ((q && (get_core_num() != 0u)))
        obj_free(q);
}

// ---- Socket / TLS（ABI 1.7、2026-10-30）----
// 下回りは mruby の Socket と同じ（net/netsock.c・net/tlsclient.c）。TCP と TLS のどちらか一方を持つ。
static void sock_err_set(const char *why) {
    if (S)
        snprintf(S->sock_err, sizeof S->sock_err, "%s",
                 (why ? why : "socket error"));
}
static struct sgx_socket *sock_alloc(void) {
    usb_lock();
    unsigned slot = MAX_SOCKETS;
    for (unsigned i = 0; (i < MAX_SOCKETS); (i++))
        if ((!S->sock[i])) {
            slot = i;
            break;
        }
    if ((slot == MAX_SOCKETS)) {
        usb_unlock();
        sock_err_set("too many sockets");
        return NULL;
    }
    struct sgx_socket *s = pmem_alloc(sizeof *s, 8, VMEM_PLANE, "sgx socket");
    if ((!s)) {
        usb_unlock();
        sock_err_set("no PSRAM for the socket");
        return NULL;
    }
    memset(s, 0, sizeof *s);
    s->owner = P;
    s->used = true;
    S->sock[slot] = s;
    usb_unlock();
    return s;
}
static void sock_free(struct sgx_socket *s) {
    if ((!s))
        return;
    S->net_busy++;
    if (s->tls) {
        tlsclient_close(s->tls);
        s->tls = NULL;
    }
    if (s->tcp) {
        netsock_close(s->tcp);
        s->tcp = NULL;
    }
    S->net_busy--;
    for (unsigned i = 0; (i < MAX_SOCKETS); (i++))
        if ((S->sock[i] == s))
            S->sock[i] = NULL;
    s->used = false;
    usb_lock();
    pmem_free(s);
    usb_unlock();
}
static void a_sock_close(sgx_socket_t *s);
static sgx_socket_t *a_sock_open(const char *host, uint16_t port,
                                 uint32_t timeout_ms) {
    if ((((!host) || (!(*host))) || (!port))) {
        sock_err_set("invalid host or port");
        return NULL;
    }
    const char *why = NULL;
    S->net_busy++;
    netsock_t *t = netsock_open(host, port, timeout_ms, (&why));
    S->net_busy--;
    if ((!t)) {
        sock_err_set(why);
        return NULL;
    }
    struct sgx_socket *s = sock_alloc();
    if ((!s)) {
        netsock_close(t);
        return NULL;
    }
    s->tcp = t;
    return s;
}
static int a_sock_start_tls(sgx_socket_t *s, const char *host, bool verify,
                            const char *ca_pem, uint32_t timeout_ms) {
    if (((!s) || (!s->used))) {
        sock_err_set("closed socket");
        return -1;
    }
    if (s->tls) {
        sock_err_set("already TLS");
        return -1;
    }
    if ((!s->tcp)) {
        sock_err_set("closed socket");
        return -1;
    }
    const char *why = NULL;
    S->net_busy++;
    tlsclient_t *t =
        tlsclient_open(s->tcp, host, verify, ca_pem, timeout_ms, (&why));
    S->net_busy--;
    if ((!t)) {
        s->tcp = NULL;
        sock_err_set(why);
        return -1;
    } // tlsclient_open が TCP も閉じる
    s->tcp = NULL;
    s->tls = t;
    return 0;
}
static sgx_socket_t *a_sock_open_tls(const char *host, uint16_t port,
                                     bool verify, const char *ca_pem,
                                     uint32_t timeout_ms) {
    sgx_socket_t *s = a_sock_open(host, port, timeout_ms);
    if ((!s))
        return NULL;
    if (a_sock_start_tls(s, host, verify, ca_pem, timeout_ms)) {
        a_sock_close(s);
        return NULL;
    }
    return s;
}
static int a_sock_write(sgx_socket_t *s, const void *buf, uint32_t len,
                        uint32_t timeout_ms) {
    if (((!s) || (!buf)))
        return -1;
    S->net_busy++;
    const int r = ((
        s->tls ? tlsclient_write(s->tls, buf, len, timeout_ms)
               : (s->tcp ? netsock_write(s->tcp, buf, len, timeout_ms) : -1)));
    S->net_busy--;
    return r;
}
static int a_sock_read(sgx_socket_t *s, void *buf, uint32_t len,
                       uint32_t timeout_ms) {
    if (((!s) || (!buf)))
        return -2;
    S->net_busy++;
    const int r =
        ((s->tls ? tlsclient_read(s->tls, buf, len, timeout_ms)
                 : (s->tcp ? netsock_read(s->tcp, buf, len, timeout_ms) : -2)));
    S->net_busy--;
    return r;
}
static void a_sock_close(sgx_socket_t *s) {
    sock_free(s);
}
static bool a_sock_closed(sgx_socket_t *s) {
    if (((!s) || (!s->used)))
        return true;
    if (s->tls)
        return tlsclient_closed(s->tls);
    if (s->tcp)
        return netsock_closed(s->tcp);
    return true;
}
static const char *a_sock_error(sgx_socket_t *s) {
    if ((s && s->tls))
        return tlsclient_error(s->tls);
    if ((s && s->tcp))
        return netsock_error(s->tcp);
    return ((S ? S->sock_err : "socket error"));
}
static unsigned a_sock_available(sgx_socket_t *s) {
    if ((!s))
        return 0;
    if (s->tls)
        return tlsclient_available(s->tls);
    if (s->tcp)
        return netsock_available(s->tcp);
    return 0;
}
static bool a_sock_peer(sgx_socket_t *s, char *ip, uint32_t n, uint16_t *port) {
    if ((((!s) || (!ip)) || (!n)))
        return false;
    ip[0] = 0;
    if (port)
        *port = 0;
    if (s->tls)
        tlsclient_peer(s->tls, ip, n, port);
    else if (s->tcp)
        netsock_peer(s->tcp, ip, n, port);
    else
        return false;
    return ((ip[0] != 0));
}

// ---- FFT（ABI 1.7、2026-10-30）----
// 作業場（FFT_WORK_BYTES(n)）は SRAM に取れればそこ、だめなら PSRAM（src/dsp/fft_work.c）。計算は src/dsp/fft_f32（2026-10-31）
static int a_fft(float *re, float *im, uint32_t n, bool inverse) {
    if ((((!re) || (!im)) || (!sgx_fft_size_ok(n))))
        return -SGX_EINVAL;
    float *w = fft_work_get(n);
    if ((!w))
        return -SGX_ENOMEM;
    const int r = sgx_fft_core(re, im, n, inverse, w);
    fft_work_put(w, n);
    return ((r ? -SGX_EINVAL : 0));
}
static int a_fft_real(const float *in, float *out, uint32_t n) {
    if ((((!in) || (!out)) || (!sgx_fft_size_ok(n))))
        return -SGX_EINVAL;
    float *w = fft_work_get(n);
    if ((!w))
        return -SGX_ENOMEM;
    const int r = sgx_fft_real_core(in, out, n, w);
    fft_work_put(w, n);
    return ((r ? -SGX_EINVAL : 0));
}

// 引数の並び（argv[0] = path）と字を 1 つの塊に写す（2026-12-19）。以前は 7 個・480 バイトの
// 決まった置き場で、入らない分を黙って落とし、`rm *.OUT` が途中までしか消さずに成功を返した
#define PROG_ARGS_MAX (256u * 1024u)
static bool prog_args_new(sgx_prog_t *g, int argc, const char *const *argv) {
    const unsigned n = ((argc > 0) ? (unsigned)argc : 0u);
    uint32_t bytes = (((n + 2u) * (uint32_t)sizeof(char *)));
    for (unsigned i = 0; ((i < n) && (bytes <= PROG_ARGS_MAX)); (i++))
        bytes += (uint32_t)(strlen(argv[i]) + 1u);
    char **v = NULL;
    if ((bytes <= PROG_ARGS_MAX)) {
        usb_lock();
        v = pmem_alloc(bytes, 8, VMEM_HEAP_HIGH, "sgx args");
        usb_unlock();
    }
    if ((!v)) {
        printf("[sgx] %s: no room for %u arguments\n", g->path, n);
        return false;
    }
    char *at = ((char *)(v + (n + 2u)));
    v[0] = g->path;
    for (unsigned i = 0; (i < n); (i++)) {
        const size_t l = ((strlen(argv[i]) + 1u));
        memcpy(at, argv[i], l);
        v[(i + 1u)] = at;
        at += l;
    }
    v[(n + 1u)] = NULL;
    g->argv = v;
    g->argc = (int)(n + 1u);
    return true;
}
static sgx_prog_t *prog_new(const char *path, const char *dir, int argc,
                            const char *const *argv) {
    sgx_prog_t *g = NULL;
    for (unsigned i = 0; (i < MAX_PROGS); (i++))
        if ((!S->prog[i].used)) {
            g = (&S->prog[i]);
            memset(g, 0, sizeof *g);
            g->id = (int)i;
            break;
        }
    if ((!g))
        return NULL;
    g->used = true;
    snprintf(g->path, sizeof g->path, "%s", path);
    snprintf(g->dir, sizeof g->dir, "%s", dir);
    if ((!prog_args_new(g, argc, argv))) {
        g->used = false;
        return NULL;
    }
    usb_lock();
    g->ra = pmem_alloc((sizeof(struct sgx_file) * MAX_RA), 8, VMEM_HEAP_HIGH,
                       "sgx files");
    usb_unlock();
    if (g->ra)
        memset(g->ra, 0, (sizeof(struct sgx_file) * MAX_RA));
    return g;
}
// プログラムの後片づけ（タスクは全部終わっている。アプリのタスクから）
static void stream_close_owner(const sgx_prog_t *g) {
    if ((S == NULL))
        return;
    for (unsigned p = 0; (p < AUDIO_MAX_VOICES); (p++)) {
        if ((stream_owner[p] != g))
            continue;
        if (S->stream_open[p]) {
            audio_stream_stop_voice(p);
            snd_set_mode(p, SND_MODE_WT);
            sndseq_reserve(p, false);
        }
        S->stream_open[p] = false;
        S->stream_req_open[p] = false;
        S->stream_req_close[p] = false;
        stream_owner[p] = NULL;
    }
}

static void prog_cleanup(sgx_prog_t *g) {
    if (((!g->used) || g->cleaned))
        return;
    if (((S->fb_lent || S->fb_spare) && (S->fb_lent_to == g)))
        a_fb_return(); // このプログラムが借りた FB のページを返す（監査 M2-13）
    stream_close_owner(g); // ABI 4.2: このプログラムが開いたストリームを止める
    for (unsigned i = 0; (g->ra && (i < MAX_RA)); (i++))
        if (g->ra[i].used) {
            rbfs_ra_close((&g->ra[i].ra));
            g->ra[i].used = false;
        }
    usb_lock();
    if (g->ra) {
        pmem_free(g->ra);
        g->ra = NULL;
    }
    if (g->argv) {
        pmem_free(g->argv);
        g->argv = NULL;
        g->argc = 0;
    }
    usb_unlock();
    sgx_store_drop_owner(
        g->id); // 残っていれば（殺された）書き戻さずに捨てる（ABI 4.0）
    userio_pio2_release(
        g->id); // PIO2 をこのプログラムが持っていたら、SM・命令・FIFO を片づける（ABI 5.0）
    userio_mculink_release(g->id); // MCULINK ハンドルを片づける（ABI 5.51）
    gfx_sys_release_owner(
        g->id); // 描画の画像を返し、FB・ビットマップの描画の状態を既定へ（ABI 5.3）
    ipc_close_owner(g); // 開いた IPC の口を閉じ、持っていたミューテックスを返す（ABI 5.42）
    for (unsigned i = 0; (i < MAX_SOCKETS); (i++))
        if ((S->sock[i] && (S->sock[i]->owner == g)))
            sock_free(S->sock[i]);
    if (g->ovl) {
        sgx_ovl_fw_free(g->ovl);
        g->ovl = NULL;
    } // オーバーレイのパックとスロット（ABI 4.1）
    usb_lock();
    for (unsigned i = 0; (i < MAX_BLOCKS); (i++))
        if (g->blk[i].p)
            give(g, i);
    for (unsigned i = 0; (i < MAX_OBJS); (i++))
        if ((S->obj[i].p && (S->obj[i].owner == g))) {
            usb_unlock();
            obj_free(S->obj[i].p);
            usb_lock();
        }
    if (g->mem) {
        flush(g->base, g->mem_bytes);
        pmem_free(g->mem);
        g->mem = NULL;
    } // .data・.bss の書き込みを捨てずに戻してから返す
    usb_unlock();
    g->cleaned = true;
    g->done = true;
    if ((g->id !=
         0)) { // シェルの子が終わった: セッションの入口（シェル）の行数へ戻す
        uint32_t mf = ((S->prog[0].used ? S->prog[0].flags : 0u));
        // 【2026-12-05、監査・低】まだ走っているほかの子（前景の 30 行のアプリなど）がいれば、
        // その行数を残す（背景の子が終わるたびにシェルの行数へ戻していた）
        for (unsigned k = 1; (k < MAX_PROGS); (k++)) {
            const sgx_prog_t *o = (&S->prog[k]);
            if (((((o != g) && o->used) && (!o->done)) &&
                (o->flags & SGX_F_FULL_TEXT)))
                mf |= SGX_F_FULL_TEXT;
        }
        full_text = (((mf & SGX_F_FULL_TEXT) != 0));
        rbterm_set_rows((full_text ? RBTERM_RING : RBTERM_ROWS));
    }
    printf("[sgx] program %d (%s) ended (code %d)\n", g->id, g->path, g->code);
}
// 終わったタスクを片づけ、タスクの無くなったプログラムを片づける（アプリのタスクから）
// 【2026-12-04、監査 H2-3】reap はアプリのタスク（sgx_session_alive）とシェル・パイプの
// タスク（sgx_prog_alive）の両方から呼ばれる。prog_cleanup の途中（usb_lock など）で切り
// 替わると、別のタスクが同じプログラムの後片づけに入り、置き場を二重に返していた。
// 1 度に 1 つのタスクだけが入る（取れなければ飛ばす。呼び手はどれも繰り返し呼ぶ）。
// ミューテックスにしないのは、prog_cleanup が中で usb_lock を取るので順の取り違えを避けるため。
static volatile bool reap_busy;
static void reap_body(void);
static void reap(void) {
    const uint32_t irq = save_and_disable_interrupts();
    const bool mine = (!reap_busy);
    if (mine)
        reap_busy = true;
    restore_interrupts(irq);
    if ((!mine))
        return;
    reap_body();
    reap_busy = false;
}
static void reap_body(void) {
    for (unsigned i = 0; (i < MAX_TASKS); (i++)) {
        struct sgx_task *t = S->task[i];
        if ((!t))
            continue;
        if (t->on_core0) {
            if (c0task_is_dead(t->c0)) {
                uint32_t cfsr = 0;
                if (((c0task_is_faulted(t->c0, (&cfsr)) && t->prog) &&
                     (!t->prog->stop_req))) {
                    const bool stkof = (((cfsr & (1u << 20)) != 0));
                    printf(
                        "[sgx] %s (core0 task %s): %s (cfsr %08lx) -- ending the program\n",
                        t->prog->path, t->name,
                        (stkof ? "stack overflow" : "fault"),
                        (unsigned long)cfsr);
                    char b[96];
                    snprintf(b, sizeof b,
                             "\n[%s in core0 task %s: the program was ended]\n",
                             (stkof ? "stack overflow" : "fault"), t->name);
                    rbterm_puts(b);
                    t->prog->code = 139;
                    t->prog->stop_req = true;
                }
                t->done = true;
                task_free(i);
            }
            continue;
        }
        if (((!t->done) &&
             (t->tcb.state ==
              MB_T_DEAD))) { // シグナル（KILL など）で終わった: 入口のタスクならプログラムも終わり（2026-10-31）
            t->done = true;
            if (((t->is_main && t->prog) && (!t->prog->done))) {
                t->prog->done = true;
                t->prog->code = ((128 + MB_SIGKILL));
            }
            printf("[sgx] task %s ended by a signal\n", t->name);
        }
        if ((t->done && (t->tcb.state == MB_T_DEAD)))
            task_free(i);
    }
    for (unsigned k = 0; (k < MAX_PROGS); (k++)) {
        sgx_prog_t *g = (&S->prog[k]);
        if ((((!g->used) || g->cleaned) || (!g->done)))
            continue;
        bool any = false;
        for (unsigned i = 0; (i < MAX_TASKS); (i++))
            if ((S->task[i] && (S->task[i]->prog == g)))
                any = true;
        if ((!any)) {
            prog_cleanup(g);
            if ((k && (!g->keep)))
                g->used = false;
        } // 番号 0（入口）とシェルの子は残す
    }
}
static int a_spawn(const char *path, int argc, const char *const *argv) {
    if ((get_core_num() == 0u))
        return -SGX_ENOTSUP;
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return -SGX_EINVAL;
    sgx_stat_t st;
    int e = a_stat(abs, (&st));
    if (e)
        return (-e);
    if (st.is_dir)
        return -SGX_EISDIR;
    usb_lock();
    uint8_t *tmp =
        pmem_alloc((st.size ? st.size : 1u), 32, VMEM_PLANE, "sgx load");
    usb_unlock();
    if ((!tmp))
        return -SGX_ENOMEM;
    uint32_t got = 0;
    e = a_read_file(abs, tmp, st.size, (&got));
    sgx_prog_t *g = NULL;
    const char *why = NULL;
    if (((!e) && (got == st.size))) {
        // 作業フォルダは呼び手のもの（2026-12-19）。以前は起こすプログラムのフォルダで、
        // `xargs rm`・`env`・`timeout` などに相対の名前を渡しても見つからなかった
        g = prog_new(abs, P->dir, argc, argv);
        why = ((g ? load_image(g, tmp, got) : "too many programs"));
    } else
        why = "could not read the file";
    usb_lock();
    pmem_free(tmp);
    usb_unlock();
    if (why) {
        printf("[sgx] spawn %s: %s\n", abs, why);
        if (g) {
            g->cleaned = false;
            prog_cleanup(g);
            g->used = false;
        }
        return -SGX_EINVAL;
    }
    if ((!task_new(g, NULL, NULL, g->stack, 0,
                   ((g->flags & SGX_F_SRAM_STACK) != 0), rb_path_base(abs),
                   true))) {
        prog_cleanup(g);
        g->used = false;
        return -SGX_ENOMEM;
    }
    printf("[sgx] spawned %s as program %d\n", abs, g->id);
    return g->id;
}
static bool a_program_alive(int id) {
    return (((((id >= 0) && (id < (int)MAX_PROGS)) && S->prog[id].used) &&
             (!S->prog[id].done)));
}
static int a_program_wait(int id, uint32_t us, int *code) {
    if (((id < 0) || (id >= (int)MAX_PROGS)))
        return -1;
    const uint64_t t0 = time_us_64();
    while (a_program_alive(id)) {
        sgx_stop_point();
        if (((us != SGX_WAIT_FOREVER) && ((time_us_64() - t0) >= us)))
            return -1;
        (void)mb_sleep_us(2000);
    }
    if (code)
        *code = S->prog[id].code;
    return 0;
}
static void a_program_stop(int id) {
    if ((((id >= 0) && (id < (int)MAX_PROGS)) && S->prog[id].used))
        S->prog[id].stop_req = true;
}
static int a_program_id(void) {
    return P->id;
}
static bool a_share_set(const char *name, void *ptr) {
    if ((((!name) || (!name[0])) || (strlen(name) > 15u)))
        return false;
    for (unsigned i = 0; (i < MAX_SHARES); (i++))
        if ((S->share[i].name[0] && (!strcmp(S->share[i].name, name)))) {
            if (ptr)
                S->share[i].p = ptr;
            else
                S->share[i].name[0] = 0;
            return true;
        }
    if ((!ptr))
        return true;
    for (unsigned i = 0; (i < MAX_SHARES); (i++))
        if ((!S->share[i].name[0])) {
            snprintf(S->share[i].name, sizeof S->share[i].name, "%s", name);
            S->share[i].p = ptr;
            return true;
        }
    return false;
}
// 倍精度の計算の表（ABI 1.1、2026-10-25）: ファームの DCP の版（pico_double。--wrap で __wrap_* になったもの）の番地を sgx_dfuncs.inc の順に。
// M33BEATOS がタスクごとに DCP の状態を保存して戻すので、いくつものタスクが使ってよい
#if defined(__CPPCHECK__) || !defined(__GNUC__)
static const void *const dfuncs[1] = {
    NULL}; // 解析の道具には代わりの表（__asm__ の名前つきの宣言と .inc の並びを読めない）
#else
#define SGX_DF(n)                                                              \
    extern const char sgxdf_##n[] __asm__(                                     \
        #n); // 名前で番地を取る（コンパイラの組み込みの sin などの宣言とぶつからないように）
// ABI 5.49（2026-12-19）: C の関数を同じ表の続きに。SGX_DFR は、pico_float の版に向け直す前の newlib の版
#define SGX_DFR(n) extern const char sgxdf_##n[] __asm__("__real_" #n);
#include "sgx_dfuncs.inc"
#include "sgx_cfuncs.inc"
#undef SGX_DFR
#undef SGX_DF
// ---- ABI 5.3: FB のプリミティブ描画（src/gfx/、SPEC_gfx.md）----
// 描く先の番号の DC を引いて呼ぶ。使えない描く先（モード 7 を開いていないビットマップなど）は何もしない
#define G_DC(t)                                                                \
    gfx_dc_t *dc = gfx_sys_dc(t);                                              \
    if (!dc)                                                                   \
    return
static const gfx_point_t *G_PTS(const int32_t *xy) {
    return (const gfx_point_t *)(const void *)xy;
} // (x, y) の対 = gfx_point_t
static void a_gfx_reset(int t) {
    gfx_sys_reset(t);
}
static uint32_t a_gfx_rgb(int t, unsigned r, unsigned g, unsigned b) {
    const gfx_surface_t *s = gfx_sys_surface(t);
    return ((s ? gfx_rgb(s, r, g, b) : 0u));
}
static void a_gfx_pen(int t, uint32_t c, unsigned w, unsigned st) {
    G_DC(t);
    gfx_set_pen(dc, c, w, st);
}
static void a_gfx_pen_ext(int t, unsigned cap, unsigned join) {
    G_DC(t);
    gfx_set_pen_ext(dc, cap, join);
}
static void a_gfx_brush(int t, uint32_t c, unsigned st) {
    G_DC(t);
    gfx_set_brush(dc, c, st);
}
static void a_gfx_bk(int t, unsigned mode, uint32_t c) {
    G_DC(t);
    gfx_set_bk(dc, mode, c);
}
static void a_gfx_rop2(int t, unsigned r) {
    G_DC(t);
    gfx_set_rop2(dc, r);
}
static void a_gfx_fill_rule(int t, unsigned r) {
    G_DC(t);
    gfx_set_fill_rule(dc, r);
}
static void a_gfx_aa(int t, bool on) {
    G_DC(t);
    gfx_set_aa(dc, on);
}
static void a_gfx_clip(int t, int32_t l, int32_t tp, int32_t r, int32_t b) {
    G_DC(t);
    gfx_set_clip(dc, l, tp, r, b);
}
static void a_gfx_matrix(int t, const int32_t m[6]) {
    G_DC(t);
    if (m)
        gfx_set_matrix(dc, m[0], m[1], m[2], m[3], m[4], m[5]);
}
static void a_gfx_concat(int t, const int32_t m[6]) {
    G_DC(t);
    if (m)
        gfx_concat_matrix(dc, m[0], m[1], m[2], m[3], m[4], m[5]);
}
static void a_gfx_get_matrix(int t, int32_t m[6]) {
    G_DC(t);
    if (m)
        gfx_get_matrix(dc, m);
}
static void a_gfx_pset(int t, int32_t x, int32_t y, uint32_t c) {
    G_DC(t);
    gfx_pset(dc, x, y, c);
}
static int32_t a_gfx_pget(int t, int32_t x, int32_t y) {
    gfx_dc_t *dc = gfx_sys_dc(t);
    return ((dc ? gfx_pget(dc, x, y) : -1));
}
static void a_gfx_move_to(int t, int32_t x, int32_t y) {
    G_DC(t);
    gfx_move_to(dc, x, y);
}
static void a_gfx_line_to(int t, int32_t x, int32_t y) {
    G_DC(t);
    gfx_line_to(dc, x, y);
}
static void a_gfx_line(int t, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    G_DC(t);
    gfx_line(dc, x0, y0, x1, y1);
}
static void a_gfx_polyline(int t, const int32_t *xy, unsigned n) {
    G_DC(t);
    if (xy)
        gfx_polyline(dc, G_PTS(xy), n);
}
static void a_gfx_polyline_to(int t, const int32_t *xy, unsigned n) {
    G_DC(t);
    if (xy)
        gfx_polyline_to(dc, G_PTS(xy), n);
}
static void a_gfx_poly_bezier(int t, const int32_t *xy, unsigned n) {
    G_DC(t);
    if (xy)
        gfx_poly_bezier(dc, G_PTS(xy), n);
}
static void a_gfx_poly_bezier_to(int t, const int32_t *xy, unsigned n) {
    G_DC(t);
    if (xy)
        gfx_poly_bezier_to(dc, G_PTS(xy), n);
}
static void a_gfx_arc(int t, int32_t l, int32_t tp, int32_t r, int32_t b,
                      int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    G_DC(t);
    gfx_arc(dc, l, tp, r, b, xs, ys, xe, ye);
}
static void a_gfx_arc_to(int t, int32_t l, int32_t tp, int32_t r, int32_t b,
                         int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    G_DC(t);
    gfx_arc_to(dc, l, tp, r, b, xs, ys, xe, ye);
}
static void a_gfx_angle_arc(int t, int32_t x, int32_t y, uint32_t r, int32_t a0,
                            int32_t sw) {
    G_DC(t);
    gfx_angle_arc(dc, x, y, r, a0, sw);
}
static void a_gfx_rectangle(int t, int32_t l, int32_t tp, int32_t r,
                            int32_t b) {
    G_DC(t);
    gfx_rectangle(dc, l, tp, r, b);
}
static void a_gfx_round_rect(int t, int32_t l, int32_t tp, int32_t r, int32_t b,
                             int32_t ew, int32_t eh) {
    G_DC(t);
    gfx_round_rect(dc, l, tp, r, b, ew, eh);
}
static void a_gfx_ellipse(int t, int32_t l, int32_t tp, int32_t r, int32_t b) {
    G_DC(t);
    gfx_ellipse(dc, l, tp, r, b);
}
static void a_gfx_polygon(int t, const int32_t *xy, unsigned n) {
    G_DC(t);
    if (xy)
        gfx_polygon(dc, G_PTS(xy), n);
}
static void a_gfx_poly_polygon(int t, const int32_t *xy, const uint32_t *counts,
                               unsigned nc) {
    G_DC(t);
    if ((xy && counts))
        gfx_poly_polygon(dc, G_PTS(xy), counts, nc);
}
static void a_gfx_pie(int t, int32_t l, int32_t tp, int32_t r, int32_t b,
                      int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    G_DC(t);
    gfx_pie(dc, l, tp, r, b, xs, ys, xe, ye);
}
static void a_gfx_chord(int t, int32_t l, int32_t tp, int32_t r, int32_t b,
                        int32_t xs, int32_t ys, int32_t xe, int32_t ye) {
    G_DC(t);
    gfx_chord(dc, l, tp, r, b, xs, ys, xe, ye);
}
static void a_gfx_fill_rect(int t, int32_t l, int32_t tp, int32_t r, int32_t b,
                            uint32_t c) {
    G_DC(t);
    gfx_fill_rect(dc, l, tp, r, b, c);
}
static void a_gfx_path_begin(int t) {
    G_DC(t);
    gfx_path_begin(dc);
}
static void a_gfx_path_end(int t) {
    G_DC(t);
    gfx_path_end(dc);
}
static void a_gfx_path_move_to(int t, int32_t x, int32_t y) {
    G_DC(t);
    gfx_path_move_to(dc, x, y);
}
static void a_gfx_path_line_to(int t, int32_t x, int32_t y) {
    G_DC(t);
    gfx_path_line_to(dc, x, y);
}
static void a_gfx_path_quad_to(int t, int32_t cx, int32_t cy, int32_t x,
                               int32_t y) {
    G_DC(t);
    gfx_path_quad_to(dc, cx, cy, x, y);
}
static void a_gfx_path_cubic_to(int t, int32_t a, int32_t b, int32_t c,
                                int32_t d, int32_t x, int32_t y) {
    G_DC(t);
    gfx_path_cubic_to(dc, a, b, c, d, x, y);
}
static void a_gfx_path_arc(int t, int32_t cx, int32_t cy, int32_t r, int32_t a0,
                           int32_t a1) {
    G_DC(t);
    gfx_path_arc(dc, cx, cy, r, a0, a1);
}
static void a_gfx_path_close(int t) {
    G_DC(t);
    gfx_path_close(dc);
}
static void a_gfx_path_fill(int t) {
    G_DC(t);
    gfx_path_fill(dc);
}
static void a_gfx_path_stroke(int t) {
    G_DC(t);
    gfx_path_stroke(dc);
}
static void a_gfx_path_fill_stroke(int t) {
    G_DC(t);
    gfx_path_fill_stroke(dc);
}
static void a_gfx_bitblt(int t, int32_t dx, int32_t dy, int32_t w, int32_t h,
                         int src, int32_t sx, int32_t sy, unsigned rop,
                         int32_t key) {
    G_DC(t);
    const gfx_surface_t *s = gfx_sys_surface(src);
    if ((((s || (rop == SGX_DSTINVERT)) || (rop == SGX_BLACKNESS)) ||
         (rop == SGX_WHITENESS)))
        gfx_bitblt(dc, dx, dy, w, h, s, sx, sy, rop, key);
}
static void a_gfx_stretch_blt(int t, int32_t dx, int32_t dy, int32_t dw,
                              int32_t dh, int src, int32_t sx, int32_t sy,
                              int32_t sw, int32_t sh, unsigned rop,
                              int32_t key) {
    G_DC(t);
    const gfx_surface_t *s = gfx_sys_surface(src);
    if (s)
        gfx_stretch_blt(dc, dx, dy, dw, dh, s, sx, sy, sw, sh, rop, key);
}
static void a_gfx_draw_dib(int t, int32_t dx, int32_t dy, int32_t dw,
                           int32_t dh, const void *bits, unsigned fmt,
                           int32_t w, int32_t h, int32_t stride,
                           const uint32_t *pal, unsigned npal, int32_t sx,
                           int32_t sy, int32_t sw, int32_t sh, unsigned rop) {
    G_DC(t);
    gfx_draw_dib(dc, dx, dy, dw, dh, bits, fmt, w, h, stride, pal, npal, sx, sy,
                 sw, sh, rop);
}
static int g_err(int rc) {
    return (((rc == -1) ? -SGX_ENOMEM : ((rc == -2) ? -SGX_EINVAL : -SGX_EIO)));
}
static int a_gfx_image_new(int32_t w, int32_t h, unsigned fmt) {
    const int id = gfx_sys_image_new(w, h, fmt);
    return (((id >= 0) ? id : g_err(id)));
}
static int a_gfx_image_load(const char *path, unsigned fmt, const char **why) {
    char abs[260];
    if (why)
        *why = NULL;
    if ((!path_of(path, abs, sizeof abs))) {
        if (why)
            *why = "bad path";
        return -SGX_EINVAL;
    }
    const char *w = NULL;
    room_begin();
    const int id = gfx_sys_image_load(abs, fmt, (&w));
    room_end();
    if (why)
        *why = w;
    return (((id >= 0) ? id : g_err(id)));
}
// 5.36: 書き出し・EXIF・変形（2026-12-05）
_Static_assert((sizeof(sgx_exif_t) == sizeof(gfx_exif_t)), "sgx_exif_t must match gfx_exif_t");
static int a_gfx_image_save(int src, const char *path, int kind, int quality) {
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return -SGX_EINVAL;
    const char *w = NULL;
    room_begin();
    const int rc = gfx_sys_image_save(src, abs, kind, quality, 0, 0, 0, 0, (&w));
    room_end();
    if (((rc < 0) && w))
        printf("[gfx] save %s: %s\n", abs, w);
    return (((rc >= 0) ? 0 : g_err(rc)));
}
static int a_gfx_image_exif(const char *path, sgx_exif_t *out) {
    char abs[260];
    if ((!out))
        return -SGX_EINVAL;
    memset(out, 0, sizeof *out);
    if ((!path_of(path, abs, sizeof abs)))
        return -SGX_EINVAL;
    gfx_exif_t e;
    room_begin();
    const int rc = gfx_sys_image_exif(abs, (&e));
    room_end();
    if ((rc < 0))
        return g_err(rc);
    memcpy(out, (&e), sizeof *out);
    return 0;
}
static int a_gfx_image_xform(int src, unsigned op, int32_t a, int32_t b, int32_t c, int32_t d) {
    const int id = gfx_sys_image_xform(src, op, a, b, c, d);
    return (((id >= 0) ? id : g_err(id)));
}
static void a_gfx_image_free(int t) {
    gfx_sys_image_free(t);
}
static int a_gfx_image_info(int t, int32_t *w, int32_t *h, unsigned *fmt) {
    return ((gfx_sys_image_size(t, w, h, fmt) ? 0 : -SGX_EINVAL));
}
static void *a_gfx_image_pixels(int t, int32_t *stride) {
    gfx_image_t *im = gfx_sys_image(t);
    if (stride)
        *stride = ((im ? im->s.stride : 0));
    return ((im ? im->s.base : NULL));
}
static void a_gfx_font(int t, unsigned face, int32_t height, unsigned weight,
                       unsigned flags, unsigned esc) {
    gfx_sys_font(t, face, height, weight, flags, esc);
}
static int a_gfx_font_file(int t, const char *path, int32_t height,
                           unsigned weight, unsigned flags, unsigned esc) {
    char abs[200];
    if (((!path) || (!path_of(path, abs, sizeof abs))))
        return -SGX_EINVAL;
    const char *why = NULL;
    const int r =
        gfx_sys_font_file(t, abs, path, height, weight, flags, esc, (&why));
    if ((!r))
        return 0;
    if ((r == -1))
        return -SGX_ENOMEM;
    if ((r == -2))
        return -SGX_EINVAL;
    if ((r == -4))
        return -SGX_ENOENT; // インストールしていない（索引が無い）
    return -SGX_EIO;
}
static void a_gfx_text_color(int t, uint32_t c, unsigned align, int32_t extra) {
    G_DC(t);
    gfx_set_text(dc, c, align, extra);
}
static void a_gfx_text_alpha(int t, unsigned body, unsigned aa) {
    G_DC(t);
    gfx_set_text_alpha(dc, body, aa);
}
static void a_gfx_text_outline(int t, uint32_t color, unsigned width) {
    G_DC(t);
    gfx_set_text_outline(dc, color, width);
}
static void a_gfx_text_shadow(int t, uint32_t color, int32_t dx, int32_t dy,
                              unsigned strength) {
    G_DC(t);
    gfx_set_text_shadow(dc, color, dx, dy, strength);
}
static void a_gfx_text_texture(int t, int image, int32_t scale_pct,
                               int32_t angle_deg) {
    G_DC(t);
    gfx_set_text_texture(dc, gfx_sys_image(image), (unsigned)scale_pct,
                         angle_deg);
}
static void a_gfx_text_rotate(int t, unsigned angle8) {
    G_DC(t);
    gfx_set_text_rotate(dc, angle8);
}
static void a_gfx_text_out(int t, int32_t x, int32_t y, const char *s,
                           uint32_t len) {
    G_DC(t);
    if (s)
        gfx_text_out(dc, x, y, s, len);
}
static void a_gfx_ext_text_out(int t, int32_t x, int32_t y, unsigned opt,
                               const int32_t *rect, const char *s, uint32_t len,
                               const int32_t *dx) {
    G_DC(t);
    if (s)
        gfx_ext_text_out(dc, x, y, opt, rect, s, len, dx);
}
static int32_t a_gfx_draw_text(int t, const char *s, uint32_t len,
                               int32_t rect[4], unsigned flags) {
    gfx_dc_t *dc = gfx_sys_dc(t);
    return ((((dc && s) && rect) ? gfx_draw_text(dc, s, len, rect, flags) : 0));
}
static void a_gfx_text_extent(int t, const char *s, uint32_t len, int32_t *w,
                              int32_t *h) {
    gfx_dc_t *dc = gfx_sys_dc(t);
    if (((!dc) || (!s))) {
        if (w)
            *w = 0;
        if (h)
            *h = 0;
        return;
    }
    gfx_text_extent(dc, s, len, w, h);
}
#undef G_DC

static const void *const dfuncs[] = {
#define SGX_DF(n) (const void *)sgxdf_##n,
#define SGX_DFR(n) SGX_DF(n)
#include "sgx_dfuncs.inc"
#include "sgx_cfuncs.inc"
#undef SGX_DFR
#undef SGX_DF
};
#endif
// 5.48: ファームの strtod / strtof（newlib、フラッシュ）をそのまま渡す（2026-12-18）
// newlib の版は大きい数で malloc を呼ぶ（ファームでは失敗して止まる）ので自前の版を（sgx_strtod.c）
static double a_strtod(const char *s, char **end) {
    return sgx_strtod(s, end);
}
static float a_strtof(const char *s, char **end) {
    return sgx_strtof(s, end);
}

static const void *const *a_double_funcs(unsigned *count) {
    if (count)
        *count = ((sizeof dfuncs / sizeof dfuncs[0]));
    return dfuncs;
}

static void *a_share_get(const char *name) {
    for (unsigned i = 0; (name && (i < MAX_SHARES)); (i++))
        if ((S->share[i].name[0] && (!strcmp(S->share[i].name, name))))
            return S->share[i].p;
    return NULL;
}
static void *a_fsel_alloc(uint32_t bytes) {
    return a_psram_alloc(bytes, 8u);
}
static void a_fsel_free(void *ptr) {
    a_psram_free(ptr);
}
static int a_file_select(const char *title, const char *start_dir,
                         const char *exts, uint32_t flags, char *out_path,
                         uint32_t out_size) {
    return sgx_file_select_run((&api), title, start_dir, exts, flags, out_path,
                               out_size, a_fsel_alloc, a_fsel_free);
}

// ---- 5.41: 文字の選択と異体字（2026-12-12）----
typedef struct {
    uint32_t *vs;
    unsigned max, n;
} ivs_take_t;
static void ivs_take(void *ctx, uint32_t base, uint32_t vs, unsigned glyph) {
    (void)base;
    (void)glyph;
    ivs_take_t *c = (ivs_take_t *)ctx;
    if ((c->vs && (c->n < c->max)))
        c->vs[c->n] = vs;
    c->n++;
}
// ---- POSIX IPC（ABI 5.42、2026-12-12、src/ipc/ipc.c）----
// 持ち主は呼んだプログラム。待つ間に止める頼みが来たら ipc が -SGX_ECANCELED で戻り、
// ここで sgx_stop_point に渡す（待ちの途中で longjmp すると、待っている数が残る）
_Static_assert((sizeof(sgx_ipc_info_t) == sizeof(ipc_info_t)),
               "sgx_ipc_info_t");
_Static_assert((sizeof(sgx_mq_attr_t) == sizeof(ipc_mq_attr_t)),
               "sgx_mq_attr_t");
static bool ipc_stop(void) {
    struct sgx_task *k = cur_task();
    return (((k != NULL) && (rb_stop_requested() || k->prog->stop_req)));
}
static int ipc_done(int rc) {
    if ((rc == -SGX_ECANCELED))
        sgx_stop_point();
    return rc;
}
static const void *ipc_owner(void) {
    return (const void *)P;
}
static int a_ipc_shm_open(const char *name, uint32_t flags, uint32_t size) {
    return ipc_shm_open(ipc_owner(), name, flags, size);
}
static void *a_ipc_shm_addr(int h, uint32_t *size) {
    return ipc_shm_addr(h, size);
}
static int a_ipc_mq_open(const char *name, uint32_t flags, uint32_t maxmsg,
                         uint32_t msgsize) {
    return ipc_mq_open(ipc_owner(), name, flags, maxmsg, msgsize);
}
static int a_ipc_mq_send(int h, const void *msg, uint32_t len, unsigned prio,
                         uint32_t timeout_us) {
    return ipc_done(ipc_mq_send(h, msg, len, prio, timeout_us, ipc_stop));
}
static int a_ipc_mq_receive(int h, void *buf, uint32_t size, unsigned *prio,
                            uint32_t timeout_us) {
    return ipc_done(ipc_mq_receive(h, buf, size, prio, timeout_us, ipc_stop));
}
static int a_ipc_mq_getattr(int h, sgx_mq_attr_t *a) {
    return ipc_mq_getattr(h, (ipc_mq_attr_t *)(void *)a);
}
static int a_ipc_sem_open(const char *name, uint32_t flags, uint32_t value) {
    return ipc_sem_open(ipc_owner(), name, flags, value);
}
static int a_ipc_sem_wait(int h, uint32_t timeout_us) {
    return ipc_done(ipc_sem_wait(h, timeout_us, ipc_stop));
}
static int a_ipc_mutex_open(const char *name, uint32_t flags) {
    return ipc_mutex_open(ipc_owner(), name, flags);
}
static int a_ipc_mutex_lock(int h, uint32_t timeout_us) {
    return ipc_done(ipc_mutex_lock(h, timeout_us, ipc_stop));
}
static int a_ipc_list(sgx_ipc_info_t *out, unsigned max) {
    return ipc_list((ipc_info_t *)(void *)out, max);
}

// ---- ABI 5.43（2026-12-14）: 標準入力・端末判定・アリーナ詳細走査 ----
extern uint32_t sh_mem_walk(sgx_mem_block_t *out, uint32_t max,
                            uint32_t *base_out, uint32_t *limit_out);
static int a_stdin_read(void *buf, uint32_t max) {
    if ((!rbterm_sink_has_in()))
        return -1;
    if (((!buf) || (!max)))
        return 0;
    return rbterm_sink_read((unsigned char *)buf, (unsigned)max);
}
static bool a_stdout_is_tty(void) {
    return (!rbterm_sink_active());
}
static uint32_t a_mem_walk(uint32_t arena, sgx_mem_block_t *out, uint32_t max,
                           uint32_t *base_out, uint32_t *limit_out) {
    if (base_out)
        *base_out = 0;
    if (limit_out)
        *limit_out = 0;
    switch (arena) {
    case SGX_MEM_ARENA_SRAM:
        return vmem_walk((vmem_walk_entry_t *)(void *)out, max, base_out,
                         limit_out);
    case SGX_MEM_ARENA_PSRAM:
        return pmem_walk((vmem_walk_entry_t *)(void *)out, max, base_out,
                         limit_out);
    case SGX_MEM_ARENA_APP:
        return app_mem_walk((vmem_walk_entry_t *)(void *)out, max);
    case SGX_MEM_ARENA_SHELL:
        return sh_mem_walk(out, max, base_out, limit_out);
    default:
        return 0;
    }
}

// ---- ABI 5.44（2026-12-14）: ドライブの容量・空き容量・FS 種別 ----
_Static_assert(sizeof(sgx_drive_stat_t) == sizeof(rbfs_drive_stat_t),
               "sgx_drive_stat_t size mismatch");
static int a_drive_stat(char letter, sgx_drive_stat_t *out) {
    if (!out)
        return -SGX_EINVAL;
    const rbfs_err_t e =
        rbfs_drive_stat(letter, (rbfs_drive_stat_t *)(void *)out);
    return (e == RBFS_OK) ? 0 : -(int)e;
}

// ---- ABI 5.45（2026-12-15）: プログラムバイナリの CPU 判別 ----
// comrun は走らせるファイルの中身を全部渡してここで決める。その形式の名前を
// 覚えておき、ファイラーから走らせたときの終わりの行に出す（2026-12-19）
static const char *cpu_fmt_last;
void sgx_cpu_format_clear(void) {
    cpu_fmt_last = NULL;
}
const char *sgx_cpu_format(void) {
    return cpu_fmt_last;
}
static int a_cpu_guess(const void *data, uint32_t len) {
    cpu_fmt_last = cpu_guess_format((const uint8_t *)data, len);
    return cpu_guess_binary((const uint8_t *)data, len);
}

static unsigned a_gfx_font_ivs(int t, uint32_t cp, uint32_t *vs,
                               unsigned max) {
    const gfx_ttf_t *ttf = gfx_sys_ttf(t);
    if ((!ttf))
        return 0;
    ivs_take_t c = {vs, max, 0};
    gfx_ttf_ivs_list(ttf, cp, ivs_take, (&c));
    return c.n;
}
static unsigned cs_ivs(uint32_t cp, uint32_t *vs, unsigned max) {
    const unsigned n = a_gfx_font_ivs(SGX_GFX_FB, cp, vs, max);
    return (((vs && (n > max)) ? max : n));
}
static uint32_t cs_pup_list(uint32_t *out, uint32_t max) {
    const gfx_ttf_t *fb = gfx_ttf_fallback(gfx_sys_ttf(SGX_GFX_FB));
    return gfx_ttf_cmap_list(fb, 0x100000u, 0x10FFFDu, out, max);
}
static void *cs_alloc(uint32_t bytes) {
    return a_psram_alloc(bytes, 8u);
}
static int a_char_select(const char *title, uint32_t cp, uint32_t flags,
                         char *out, uint32_t out_size) {
    static const sgx_cs_env_t env = {cs_alloc, a_fsel_free, cs_pup_list,
                                     cs_ivs};
    return sgx_char_select_run((&api), (&env), title, cp, flags, out,
                               out_size);
}

static const sgx_api_t api = {
    .abi_major = SGX_ABI_MAJOR,
    .abi_minor = SGX_ABI_MINOR,
    .size = sizeof(sgx_api_t),
    .exit = a_exit,
    .stop_requested = a_stop_requested,
    .sleep_us = a_sleep_us,
    .yield = a_yield,
    .ms = a_ms,
    .us = a_us,
    .utc_us = a_utc_us,
    .clock_set = a_clock_set,
    .random_seed = a_seed,
    .log = a_log,
    .vsnprintf = a_vsnprintf,
    .term_write = a_term_write,
    .term_getline = a_term_getline,
    .program_dir = a_program_dir,
    .program_path = a_program_path,
    .psram_alloc = a_psram_alloc,
    .psram_free = a_psram_free,
    .psram_largest = a_psram_largest,
    .sram_alloc = a_sram_alloc,
    .sram_free = a_sram_free,
    .sram_largest = a_sram_largest,
    .fb_borrow = a_fb_borrow,
    .fb_return = a_fb_return,
    .mode = a_mode,
    .set_mode = a_set_mode,
    .fb_visible = a_fb_visible,
    .set_fb_visible = a_set_fb_visible,
    .text_visible = a_text_visible,
    .set_text_visible = a_set_text_visible,
    .wait_frames = a_wait_frames,
    .frame_count = a_frame_count,
    .video_info = a_video_info,
    .rgb = a_rgb,
    .fb_pages = a_fb_pages,
    .disp_page = a_disp_page,
    .set_disp_page = a_set_disp_page,
    .write_page = a_write_page,
    .set_write_page = a_set_write_page,
    .fb_page = a_fb_page,
    .fb_bits = a_fb_bits,
    .fb_palette = a_fb_palette,
    .fb_palette_get = a_fb_palette_get,
    .fb_clear = a_fb_clear,
    .fb_pset = a_fb_pset,
    .fb_pget = a_fb_pget,
    .fb_line = a_fb_line,
    .fb_rect = a_fb_rect,
    .fb_fill_rect = a_fb_fill_rect,
    .fb_triangle = a_fb_triangle,
    .fb_fill_triangle = a_fb_fill_triangle,
    .fb_blit = a_fb_blit,
    .fb_get_block = a_fb_get_block,
    .fb_put_block = a_fb_put_block,
    .lr_ready = a_lr_ready,
    .lr_pattern = a_lr_pattern,
    .lr_map = a_lr_map,
    .lr_palette = a_lr_palette,
    .lr_planes = a_lr_planes,
    .lr_palettes = a_lr_palettes,
    .lr_oam = a_lr_oam,
    .lr_ctrl = a_lr_ctrl,
    .lr_commit = a_lr_commit,
    .bm_vram = a_bm_vram,
    .bm_palette = a_bm_palette,
    .bm_palette_get = a_bm_palette_get,
    .bm_back = a_bm_back,
    .bm_present = a_bm_present,
    .bm_wrap_clear = a_bm_wrap_clear,
    .bm_wrap_set = a_bm_wrap_set,
    .bm_page_back = a_bm_page_back,
    .bm_page_flip = a_bm_page_flip,
    .bm_flush = a_bm_flush,
    .midi_available = a_midi_available,
    .midi_read = a_midi_read,
    .midi_write = a_midi_write,
    .midi_available_bytes = a_midi_available_bytes,
    .midi_usb_available = a_midi_usb_available,
    .midi_set_route = a_midi_set_route,
    .midi_input_route = a_midi_input_route,
    .midi_output_route = a_midi_output_route,
    .gpio_init = a_gpio_init,
    .gpio_set_dir = a_gpio_set_dir,
    .gpio_set_pull = a_gpio_set_pull,
    .gpio_set_function = a_gpio_set_function,
    .gpio_put = a_gpio_put,
    .gpio_get = a_gpio_get,
    .pio2_available = a_pio2_available,
    .pio2_load = a_pio2_load,
    .pio2_insn = a_pio2_insn,
    .pio2_load_staged = a_pio2_load_staged,
    .pio2_gpio_init = a_pio2_gpio_init,
    .pio2_sm_claim = a_pio2_sm_claim,
    .pio2_sm_unclaim = a_pio2_sm_unclaim,
    .pio2_sm_config = a_pio2_sm_config,
    .pio2_sm_pins = a_pio2_sm_pins,
    .pio2_sm_shift = a_pio2_sm_shift,
    .pio2_sm_clkdiv = a_pio2_sm_clkdiv,
    .pio2_sm_enable = a_pio2_sm_enable,
    .pio2_sm_restart = a_pio2_sm_restart,
    .pio2_sm_clear_fifos = a_pio2_sm_clear_fifos,
    .pio2_sm_exec = a_pio2_sm_exec,
    .pio2_sm_put = a_pio2_sm_put,
    .pio2_sm_get = a_pio2_sm_get,
    .pio2_sm_tx_level = a_pio2_sm_tx_level,
    .pio2_sm_rx_level = a_pio2_sm_rx_level,
    .pio2_sm_tx_full = a_pio2_sm_tx_full,
    .pio2_sm_rx_empty = a_pio2_sm_rx_empty,
    .pio2_sm_set_pins = a_pio2_sm_set_pins,
    .pio2_sm_set_pindirs = a_pio2_sm_set_pindirs,
    .pio2_sm_drain_tx = a_pio2_sm_drain_tx,
    .pio2_irq_flags = a_pio2_irq_flags,
    .pio2_irq_clear = a_pio2_irq_clear,
    .adc_read = a_adc_read,
    .adc_start = a_adc_start,
    .adc_stop = a_adc_stop,
    .adc_active = a_adc_active,
    .adc_stats = a_adc_stats,
    .adc_pins = a_adc_pins,
    .adc_can_read = a_adc_can_read,
    .adc_capture = a_adc_capture,
    .adc_temperature_mc = a_adc_temperature_mc,
    .gfx_reset = a_gfx_reset,
    .gfx_rgb = a_gfx_rgb,
    .gfx_pen = a_gfx_pen,
    .gfx_pen_ext = a_gfx_pen_ext,
    .gfx_brush = a_gfx_brush,
    .gfx_bk = a_gfx_bk,
    .gfx_rop2 = a_gfx_rop2,
    .gfx_fill_rule = a_gfx_fill_rule,
    .gfx_aa = a_gfx_aa,
    .gfx_clip = a_gfx_clip,
    .gfx_matrix = a_gfx_matrix,
    .gfx_concat = a_gfx_concat,
    .gfx_get_matrix = a_gfx_get_matrix,
    .gfx_pset = a_gfx_pset,
    .gfx_pget = a_gfx_pget,
    .gfx_move_to = a_gfx_move_to,
    .gfx_line_to = a_gfx_line_to,
    .gfx_line = a_gfx_line,
    .gfx_polyline = a_gfx_polyline,
    .gfx_polyline_to = a_gfx_polyline_to,
    .gfx_poly_bezier = a_gfx_poly_bezier,
    .gfx_poly_bezier_to = a_gfx_poly_bezier_to,
    .gfx_arc = a_gfx_arc,
    .gfx_arc_to = a_gfx_arc_to,
    .gfx_angle_arc = a_gfx_angle_arc,
    .gfx_rectangle = a_gfx_rectangle,
    .gfx_round_rect = a_gfx_round_rect,
    .gfx_ellipse = a_gfx_ellipse,
    .gfx_polygon = a_gfx_polygon,
    .gfx_poly_polygon = a_gfx_poly_polygon,
    .gfx_pie = a_gfx_pie,
    .gfx_chord = a_gfx_chord,
    .gfx_fill_rect = a_gfx_fill_rect,
    .gfx_path_begin = a_gfx_path_begin,
    .gfx_path_end = a_gfx_path_end,
    .gfx_path_move_to = a_gfx_path_move_to,
    .gfx_path_line_to = a_gfx_path_line_to,
    .gfx_path_quad_to = a_gfx_path_quad_to,
    .gfx_path_cubic_to = a_gfx_path_cubic_to,
    .gfx_path_arc = a_gfx_path_arc,
    .gfx_path_close = a_gfx_path_close,
    .gfx_path_fill = a_gfx_path_fill,
    .gfx_path_stroke = a_gfx_path_stroke,
    .gfx_path_fill_stroke = a_gfx_path_fill_stroke,
    .gfx_bitblt = a_gfx_bitblt,
    .gfx_stretch_blt = a_gfx_stretch_blt,
    .gfx_draw_dib = a_gfx_draw_dib,
    .gfx_image_new = a_gfx_image_new,
    .gfx_image_load = a_gfx_image_load,
    .gfx_image_free = a_gfx_image_free,
    .gfx_image_info = a_gfx_image_info,
    .gfx_image_pixels = a_gfx_image_pixels,
    .gfx_font = a_gfx_font,
    .gfx_text_color = a_gfx_text_color,
    .gfx_text_out = a_gfx_text_out,
    .gfx_ext_text_out = a_gfx_ext_text_out,
    .gfx_draw_text = a_gfx_draw_text,
    .gfx_text_extent = a_gfx_text_extent,
    .music_play_mem = a_music_play_mem, // 5.5
    .create_file = a_create_file,
    .ra_write = a_ra_write, // 5.6
    .music_pcm_open = a_music_pcm_open,
    .music_pcm_read = a_music_pcm_read,
    .music_pcm_close = a_music_pcm_close, // 5.7
    .ime_key = sgx_ime_key,
    .ime_on = a_ime_on,
    .ime_composing = a_ime_composing,
    .ime_draw = a_ime_draw,
    .ime_state = a_ime_state,
    .ime_cancel = a_ime_cancel, // 5.9
    .macro_run = a_macro_run,   // 5.10
    .run_context = a_run_context,
    .progress_box = a_progress_box, // 5.11
    .arc_mem = a_arc_mem,
    .arc_file = a_arc_file,
    .arc_list = a_arc_list,
    .arc_extract = a_arc_extract,
    .arc_create = a_arc_create,
    .arc_why = a_arc_why, // 5.12
    .text_cols = a_text_cols,
    .text_rows = a_text_rows,
    .text_clear = a_text_clear,
    .text_put = a_text_put,
    .text_puts = a_text_puts,
    .text_get = a_text_get,
    .text_palette_get = a_text_palette_get,
    .term_attr = a_term_attr,
    .term_set_attr = a_term_set_attr,
    .term_locate = a_term_locate,
    .term_cursor = a_term_cursor,
    .term_clear = a_term_clear,
    .font_glyph = a_font_glyph,
    .key = a_key,
    .key_clear = a_key_clear,
    .key_down = a_key_down,
    .keyboard = a_keyboard,
    .mouse = a_mouse,
    .tablet = a_tablet,
    .pad = a_pad,
    .snd_ports = a_snd_ports,
    .snd_open = a_snd_open,
    .snd_note_on = a_snd_note_on,
    .snd_note_off = a_snd_note_off,
    .snd_volume = a_snd_volume,
    .snd_expression = a_snd_expression,
    .snd_adsr = a_snd_adsr,
    .snd_wave = a_snd_wave,
    .snd_bend = a_snd_bend,
    .snd_freq_mhz = a_snd_freq_mhz,
    .snd_all_off = a_snd_all_off,
    .snd_master = a_snd_master,
    .snd_mode = a_snd_mode,
    .snd_set_mode = a_snd_set_mode,
    .snd_level = a_snd_level,
    .snd_phase = a_snd_phase,
    .seq_play = a_seq_play,
    .seq_stop = a_seq_stop,
    .seq_pause = a_seq_pause,
    .seq_playing = a_seq_playing,
    .seq_paused = a_seq_paused,
    .seq_position_ms = a_seq_position_ms,
    .seq_length_ms = a_seq_length_ms,
    .seq_tempo = a_seq_tempo,
    .seq_sfx = a_seq_sfx,
    .seq_sfx_stop = a_seq_sfx_stop,
    .seq_sfx_playing = a_seq_sfx_playing,
    .seq_reserve = a_seq_reserve,
    .pcm_open = a_pcm_open,
    .pcm_close = a_pcm_close,
    .pcm_play = a_pcm_play,
    .pcm_set_volume = a_pcm_set_volume,
    .pcm_stop = a_pcm_stop,
    .pcm_playing = a_pcm_playing,
    .stream_open = a_stream_open,
    .stream_write = a_stream_write,
    .stream_space = a_stream_space,
    .stream_close = a_stream_close,
    .stream_underruns = a_stream_underruns,
    .music_play = a_music_play,
    .music_stop = a_music_stop,
    .music_pause = a_music_pause,
    .music_volume = a_music_volume,
    .music_info = a_music_info,
    .music_seek = a_music_seek,
    .music_settings_reload = a_music_settings_reload,
    .music_ssg_pct = a_music_ssg_pct,
    .music_sn_pct = a_music_sn_pct,
    .music_voice_chip = a_music_voice_chip,
    .music_render_wav = a_music_render_wav,
    .music_render_progress = a_music_render_progress,
    .mouse_warp = a_mouse_warp,
    .music_tap = a_music_tap,
    .strerror = a_strerror,
    .stat = a_stat,
    .list = a_list,
    .read_file = a_read_file,
    .write_file = a_write_file,
    .remove = a_remove,
    .mkdir = a_mkdir,
    .rename = a_rename,
    .set_attr = a_set_attr,
    .writable = a_writable,
    .ra_open = a_ra_open,
    .ra_read = a_ra_read,
    .ra_size = a_ra_size,
    .ra_close = a_ra_close,
    .drives = a_drives,
    .storage = a_storage,
    .sys_info = a_sys_info,
    .task_create = a_task_create,
    .task_alive = a_task_alive,
    .task_join = a_task_join,
    .task_exit = a_task_exit,
    .task_self = a_task_self,
    .mutex_new = a_mutex_new,
    .mutex_lock = a_mutex_lock,
    .mutex_unlock = a_mutex_unlock,
    .mutex_free = a_mutex_free,
    .sem_new = a_sem_new,
    .sem_take = a_sem_take,
    .sem_give = a_sem_give,
    .sem_free = a_sem_free,
    .queue_new = a_queue_new,
    .queue_send = a_queue_send,
    .queue_recv = a_queue_recv,
    .queue_free = a_queue_free,
    .spawn = a_spawn,
    .program_alive = a_program_alive,
    .program_wait = a_program_wait,
    .program_stop = a_program_stop,
    .program_id = a_program_id,
    .share_set = a_share_set,
    .share_get = a_share_get,
    .double_funcs = a_double_funcs,
    .raster_clear = a_raster_clear,
    .raster_backdrop = a_raster_backdrop,
    .raster_lowres = a_raster_lowres,
    .raster_wave = a_raster_wave,
    // ABI 1.7（2026-10-30）: Socket / TLS と FFT / ABI 1.8: ローレゾのアルファを削除
    .sock_open = a_sock_open,
    .sock_open_tls = a_sock_open_tls,
    .sock_start_tls = a_sock_start_tls,
    .sock_write = a_sock_write,
    .sock_read = a_sock_read,
    .sock_close = a_sock_close,
    .sock_closed = a_sock_closed,
    .sock_error = a_sock_error,
    .sock_available = a_sock_available,
    .sock_peer = a_sock_peer,
    .fft = a_fft,
    .fft_real = a_fft_real,
    // ABI 3.1（2026-11-02）: メモリの使用量とタスクの一覧
    .mem_info = a_mem_info,
    .task_info = a_task_info,
    // ABI 3.2（2026-11-03）: S: のクラスタ地図とデフラグ・エンフラグ・0 クリア
    .sysdisk_clusters = a_sysdisk_clusters,
    .sysdisk_free_clusters = a_sysdisk_free_clusters,
    .sysdisk_free_bytes = a_sysdisk_free_bytes,
    .sysdisk_cluster_map = a_sysdisk_cluster_map,
    .sysdisk_defrag_start_dir = a_sysdisk_defrag_start_dir,
    .sysdisk_defrag_step = a_sysdisk_defrag_step,
    .sysdisk_enfrag_start = a_sysdisk_enfrag_start,
    .sysdisk_enfrag_step = a_sysdisk_enfrag_step,
    .sysdisk_enfrag_seed = a_sysdisk_enfrag_seed,
    .sysdisk_zero_start = a_sysdisk_zero_start,
    .sysdisk_zero_step = a_sysdisk_zero_step,
    .sysdisk_work_active = a_sysdisk_work_active,
    .sysdisk_work_abort = a_sysdisk_work_abort,
    .translate = a_translate,
    .request_tracker = a_request_tracker,
    // ABI 3.5（2026-11-06）: stderr
    .term_write_err = a_term_write_err,
    .store_open = a_store_open,
    .store_close = a_store_close,
    .store_get = a_store_get,
    .store_release = a_store_release,
    .store_prefetch = a_store_prefetch,
    .store_flush = a_store_flush,
    .store_stats = a_store_stats,
    .store_error = a_store_error,
    .fb_lend_spare = a_fb_lend_spare,
    .ovl_open = a_ovl_open,
    .ovl_add_slot = a_ovl_add_slot,
    .ovl_add_slot_mem = a_ovl_add_slot_mem,
    .ovl_count = a_ovl_count,
    .ovl_find = a_ovl_find,
    .ovl_info = a_ovl_info,
    .ovl_load = a_ovl_load,
    .ovl_bind = a_ovl_bind,
    .ovl_unload = a_ovl_unload,
    .ovl_loaded = a_ovl_loaded,
    .ovl_pin = a_ovl_pin,
    .ovl_unpin = a_ovl_unpin,
    .ovl_gen = a_ovl_gen,
    .ovl_stats = a_ovl_stats,
    .ovl_close = a_ovl_close,
    // ABI 5.13（2026-11-20）: パッドの記述子の生情報
    .pad_ex = a_pad_ex,
    .pad_rumble = a_pad_rumble,
    // ABI 5.17（2026-11-24）: コア稼働率・描画統計
    .core_stat = a_core_stat,
    // ABI 5.18（2026-11-24）: モード 2 FB の動的解放・再確保
    .fb_release = a_fb_release,
    .fb_acquire = a_fb_acquire,
    .fb_acquire_ex = a_fb_acquire_ex,
    .sjis_to_ucs = a_sjis_to_ucs, // 5.40
    .char_select = a_char_select, // 5.41
    .gfx_font_ivs = a_gfx_font_ivs,
    .ipc_shm_open = a_ipc_shm_open, // 5.42
    .ipc_shm_addr = a_ipc_shm_addr,
    .ipc_mq_open = a_ipc_mq_open,
    .ipc_mq_send = a_ipc_mq_send,
    .ipc_mq_receive = a_ipc_mq_receive,
    .ipc_mq_getattr = a_ipc_mq_getattr,
    .ipc_sem_open = a_ipc_sem_open,
    .ipc_sem_wait = a_ipc_sem_wait,
    .ipc_sem_post = ipc_sem_post,
    .ipc_sem_getvalue = ipc_sem_getvalue,
    .ipc_mutex_open = a_ipc_mutex_open,
    .ipc_mutex_lock = a_ipc_mutex_lock,
    .ipc_mutex_unlock = ipc_mutex_unlock,
    .ipc_close = ipc_close,
    .ipc_unlink = ipc_unlink,
    .ipc_list = a_ipc_list,
    .stdin_read = a_stdin_read,
    .stdout_is_tty = a_stdout_is_tty,
    .mem_walk = a_mem_walk,
    .drive_stat = a_drive_stat,
    // ABI 5.19（2026-11-24）: Core 0 サブタスク起動・コア識別・サブタスク稼働率
    .task_create_core0 = a_task_create_core0,
    .core_id = a_core_id,
    .core_stat_sub = a_core_stat_sub,
    // ABI 5.21（2026-11-29、α3）: ローレゾ面の BG 0〜3
    .lr_bg_set = a_lr_bg_set,
    .lr_bg_get = a_lr_bg_get,
    .lr_m7_set_affine = a_lr_m7_set_affine,
    .lr_m7_set_matrix = a_lr_m7_set_matrix,
    .lr_m7_set_line = a_lr_m7_set_line,
    .lr_m7_clear_lines = a_lr_m7_clear_lines,
    .lr_m7_begin = a_lr_m7_begin,
    .lr_m7_commit = a_lr_m7_commit,
    .lr_m7_set_over = a_lr_m7_set_over,
    .lr_m7_get_over = a_lr_m7_get_over,
    .gfx_font_file = a_gfx_font_file, // 5.24
    .gfx_text_alpha = a_gfx_text_alpha, // 5.25
    .gfx_text_outline = a_gfx_text_outline, // 5.26
    .gfx_text_shadow = a_gfx_text_shadow, // 5.27
    .gfx_text_texture = a_gfx_text_texture, // 5.28
    .gfx_text_rotate = a_gfx_text_rotate, // 5.29
    .ime_candidate_count = a_ime_candidate_count, // 5.30
    .ime_candidate = a_ime_candidate,
    .ime_selected_candidate = a_ime_selected_candidate,
    .ime_select_candidate = a_ime_select_candidate,
    .ime_converting = a_ime_converting,
    .ime_preedit = a_ime_preedit,
    .lr_m7_set_plane = a_lr_m7_set_plane, // 5.31
    .lr_m7_get_plane = a_lr_m7_get_plane,
    .lr_obj_set_transform = a_lr_obj_set_transform, // 5.32
    .lr_obj_get_transform = a_lr_obj_get_transform,
    .gfx_font_gids = a_gfx_font_gids, // 5.33
    .gfx_font_metrics = a_gfx_font_metrics,
    .gfx_font_advance = a_gfx_font_advance,
    .gfx_font_subset = a_gfx_font_subset,
    .core_stat_wait = a_core_stat_wait, // 5.34
    .ime_bunsetsu_count = a_ime_bunsetsu_count, // 5.35
    .ime_bunsetsu_selected = a_ime_bunsetsu_selected,
    .ime_bunsetsu_text = a_ime_bunsetsu_text,
    .ime_view_count = a_ime_view_count,
    .ime_view_item = a_ime_view_item,
    .ime_view_selected = a_ime_view_selected,
    .ime_view_select = a_ime_view_select,
    .ime_view_window = a_ime_view_window,
    .gfx_image_save = a_gfx_image_save,
    .gfx_image_exif = a_gfx_image_exif,
    .gfx_image_xform = a_gfx_image_xform,
    .file_select = a_file_select, // 5.37
    .cpu_guess = a_cpu_guess, // 5.45
    .strtod = a_strtod,       // 5.48
    .strtof = a_strtof,
    .pio_available_mask = a_pio_available_mask, // 5.50
    .pio_select = a_pio_select,
    .pio_set_gpio_base = a_pio_set_gpio_base,
    .mculink_open = userio_mculink_open, // 5.51
    .mculink_close = userio_mculink_close,
    .mculink_poll = userio_mculink_poll,
    .mculink_send = userio_mculink_send,
    .mculink_recv = userio_mculink_recv,
    .mculink_state = userio_mculink_state,
    .mculink_mtu = userio_mculink_mtu,
    .mculink_tx_space = userio_mculink_tx_space,
    .mculink_stats = userio_mculink_stats,
};

// ---- 走らせる・後片づけ（アプリのタスクから。rbrun.c）----
static const char *session_start_common(const uint8_t *img, uint32_t n,
                                        const char *file, const char *path,
                                        const char *dir, int argc,
                                        const char *const *argv, char *name,
                                        unsigned name_n);
const char *sgx_session_start(const uint8_t *img, uint32_t n, const char *path,
                              const char *dir, int argc,
                              const char *const *argv, char *name,
                              unsigned name_n) {
    return session_start_common(img, n, NULL, path, dir, argc, argv, name,
                                name_n);
}
// ファイルの .sgx を、丸ごと読まずに置き場へ直に読んで走らせる（2026-11-06、ABI 4.0 の実装。abs は絶対パス）
const char *sgx_session_start_file(const char *abs, const char *dir, int argc,
                                   const char *const *argv, char *name,
                                   unsigned name_n) {
    return session_start_common(NULL, 0, abs, abs, dir, argc, argv, name,
                                name_n);
}
static const char *session_start_common(const uint8_t *img, uint32_t n,
                                        const char *file, const char *path,
                                        const char *dir, int argc,
                                        const char *const *argv, char *name,
                                        unsigned name_n) {
    if ((!S)) {
        S = pmem_alloc(sizeof *S, 8, VMEM_HEAP_HIGH, "sgx state");
        if ((!S))
            return "no PSRAM";
        mb_mutex_init((&term_lock), "sgx term");
    }
    memset(S, 0, sizeof *S);
    sgx_store_drop_owner(
        -1); // 前のセッションの残り（ABI 4.0 のブロックストア）
    S->active = true;
    usbwatch_hold_drop =
        true; // 使っていない機器を抜いても USB のホストを作り直さない（Doom から）
    usbufi_play_stop(); // CD の先読みは PSRAM を使う（2026-10-24、ユーザー指示）
    rbfs_cache_release_wait(); // exFAT・NTFS の 2MB を返す（大きい world の画面のため。2026-11-09）
    sgx_prog_t *g = prog_new(path, dir, argc, argv);
    const char *e =
        (((!g) ? "no room"
               : (file ? load_image_file(g, file) : load_image(g, img, n))));
    if ((!e)) {
        const sgx_header_t *h = (const sgx_header_t *)(const void *)g->base;
        snprintf(name, name_n, "%.*s", (int)sizeof h->name, h->name);
        S->flags = g->flags;
        full_text = (((g->flags & SGX_F_FULL_TEXT) != 0));
        if (full_text)
            rbterm_set_rows(RBTERM_RING);
        if ((!task_new(g, NULL, NULL, g->stack, 0,
                       ((g->flags & SGX_F_SRAM_STACK) != 0), name, true)))
            e = "could not start the task";
        else
            printf("[sgx] run %s (%s, %lu KB at 0x%08lx, stack %lu KB)\n", path,
                   name, (unsigned long)(g->mem_bytes / 1024u),
                   (unsigned long)(uintptr_t)g->base,
                   (unsigned long)(g->stack / 1024u));
    }
    if (e) {
        if (g) {
            prog_cleanup(g);
        }
        S->active = false;
        usbwatch_hold_drop = false;
    }
    return e;
}
// ファームに組み込んだプログラム（sgbasic、2026-10-31）を、SGX のプログラムと同じ段取り（関数の表・タスク・止め方・後片づけ）で走らせる。
// 像は読み込まない（コードはフラッシュ、大域の変数はプログラムの側が走らせるたびに初めに戻す）。path は argv[0]、dir はプログラムのフォルダ（相対パスの起点）
const char *
sgx_session_start_builtin(int (*entry)(const void *api, int argc, char **argv),
                          const char *title, uint32_t stack, uint32_t flags,
                          const char *path, const char *dir, int argc,
                          const char *const *argv) {
    if ((!S)) {
        S = pmem_alloc(sizeof *S, 8, VMEM_HEAP_HIGH, "sgx state");
        if ((!S))
            return "no PSRAM";
        mb_mutex_init((&term_lock), "sgx term");
    }
    memset(S, 0, sizeof *S);
    sgx_store_drop_owner(
        -1); // 前のセッションの残り（ABI 4.0 のブロックストア）
    S->active = true;
    usbwatch_hold_drop = true;
    usbufi_play_stop();
    rbfs_cache_release_wait(); // exFAT・NTFS の 2MB を返す（2026-11-09）
    sgx_prog_t *g = prog_new(path, dir, argc, argv);
    const char *e = ((g ? NULL : "no room"));
    if ((!e)) {
        g->builtin = (sgx_entry_t)entry;
        g->stack = stack;
        g->flags =
            flags; // 関数の表は sgx_api_t（ヘッダは SDK を読まないので const void * で受ける）
        S->flags = flags;
        full_text = (((flags & SGX_F_FULL_TEXT) != 0));
        if (full_text)
            rbterm_set_rows(RBTERM_RING);
        if ((!task_new(g, NULL, NULL, g->stack, 0,
                       ((flags & SGX_F_SRAM_STACK) != 0), title, true)))
            e = "could not start the task";
        else
            printf("[sgx] run %s (built-in %s, stack %lu KB)\n", path, title,
                   (unsigned long)(stack / 1024u));
    }
    if (e) {
        if (g) {
            prog_cleanup(g);
        }
        S->active = false;
        usbwatch_hold_drop = false;
    }
    return e;
}
// シェル sgsh の子として、ファームに組み込んだプログラムをもう 1 つ同じ session に足す（2026-11-02）。
// 入口のプログラム（シェル）はそのまま。終わっても項番を残すので、呼び手が sgx_prog_release で返す。
int sgx_spawn_builtin(int (*entry)(const void *api, int argc, char **argv),
                      const char *title, uint32_t stack, uint32_t flags,
                      const char *path, const char *dir, int argc,
                      const char *const *argv, const rbterm_sink_t *sink) {
    if (((!S) || (!S->active)))
        return -SGX_ENODEV;
    sgx_prog_t *g = prog_new(path, dir, argc, argv);
    if ((g && sink)) {
        g->sink = (*sink);
        g->has_sink = true;
    } // 入口のタスクが結ぶ（2026-11-06）
    if ((!g))
        return -SGX_ENOMEM;
    g->builtin = (sgx_entry_t)entry;
    g->stack = stack;
    g->flags = flags;
    g->keep = true;
    // シェル（prio 0）より低い prio 1。シェルが待つ間に子が走り、シェルは 2ms ごとに目を覚まして止める頼みを見られる
    if ((!task_new(g, NULL, NULL, stack, 1, ((flags & SGX_F_SRAM_STACK) != 0),
                   (title ? title : "sgx"), true))) {
        prog_cleanup(g);
        g->used = false;
        return -SGX_ENOMEM;
    }
    printf("[sgx] spawned built-in %s as program %d\n", path, g->id);
    return g->id;
}
// シェル sgsh の子として、.sgx の像を同じ session に足す（2026-11-02、段 4）。
int sgx_spawn_program(const char *path, const char *dir, int argc,
                      const char *const *argv, const rbterm_sink_t *sink) {
    if (((!S) || (!S->active)))
        return -SGX_ENODEV;
    sgx_stat_t st;
    int e = a_stat(path, (&st));
    if (e)
        return (-e);
    if (st.is_dir)
        return -SGX_EISDIR;
    char abs[260];
    if ((!path_of(path, abs, sizeof abs)))
        return -SGX_EINVAL;
    // 置き場へ直に読む（2026-11-06。以前は丸ごと別に読んでから写していた）
    sgx_prog_t *g = prog_new(path, dir, argc, argv);
    if ((g && sink)) {
        g->sink = (*sink);
        g->has_sink = true;
    } // 入口のタスクが結ぶ（2026-11-06）
    const char *why = ((g ? load_image_file(g, abs) : "too many programs"));
    if (why) {
        printf("[sgx] spawn %s: %s\n", path, why);
        if (g) {
            g->cleaned = false;
            prog_cleanup(g);
            g->used = false;
        }
        // 理由を番号に（2026-11-06。以前はどれも EINVAL で、PSRAM が足りないのか像が壊れているのか分からなかった）
        if (strstr(why, "PSRAM"))
            return -SGX_ENOMEM;
        if ((strstr(why, "open") || strstr(why, "read")))
            return -SGX_EIO;
        if ((strstr(why, "ABI") || strstr(why, "not an SGX")))
            return -SGX_ENOTSUP;
        return -SGX_EINVAL;
    }
    g->keep = true;
    full_text = (((g->flags & SGX_F_FULL_TEXT) !=
                  0)); // タスクが走り出す前に（30 行を使う子）
    if (full_text)
        rbterm_set_rows(RBTERM_RING);
    if ((!task_new(g, NULL, NULL, g->stack, 1,
                   ((g->flags & SGX_F_SRAM_STACK) != 0), rb_path_base(path),
                   true))) {
        prog_cleanup(g);
        g->used = false;
        full_text = false;
        rbterm_set_rows(RBTERM_ROWS);
        return -SGX_ENOMEM;
    }
    printf("[sgx] spawned %s as program %d\n", path, g->id);
    return g->id;
}

// ファームに埋め込んだ像を、いまのセッションの子として走らせる（シェルの sgcalc など。2026-11-04）
int sgx_spawn_image(const uint8_t *img, uint32_t n, const char *title,
                    const char *dir, int argc, const char *const *argv,
                    const rbterm_sink_t *sink) {
    if (((((!S) || (!S->active)) || (!img)) || (!n)))
        return -SGX_ENODEV;
    // シェルの台本を読んだあとなどは exFAT・NTFS の 2MB キャッシュが PSRAM の空きを
    // 2 つに割っている。comrun の子（2.3MB）を載せる前に返す（2026-12-17。`.CSH` →
    // RUN.CSH → comrun が PSRAM 不足で起動しなかった）
    fs_cache_release();
    sgx_prog_t *g = prog_new(title, dir, argc, argv);
    if ((g && sink)) {
        g->sink = (*sink);
        g->has_sink = true;
    } // 入口のタスクが結ぶ（2026-11-06）
    const char *why = ((g ? load_image(g, img, n) : "too many programs"));
    if (why) {
        printf("[sgx] spawn %s: %s\n", title, why);
        if (g) {
            g->cleaned = false;
            prog_cleanup(g);
            g->used = false;
        }
        return -SGX_EINVAL;
    }
    g->keep = true;
    full_text = (((g->flags & SGX_F_FULL_TEXT) !=
                  0)); // タスクが走り出す前に（30 行を使う子）
    if (full_text)
        rbterm_set_rows(RBTERM_RING);
    if ((!task_new(g, NULL, NULL, g->stack, 1,
                   ((g->flags & SGX_F_SRAM_STACK) != 0), rb_path_base(title),
                   true))) {
        prog_cleanup(g);
        g->used = false;
        full_text = false;
        rbterm_set_rows(RBTERM_ROWS);
        return -SGX_ENOMEM;
    }
    printf("[sgx] spawned %s as program %d\n", title, g->id);
    return g->id;
}
bool sgx_prog_alive(int id) {
    if ((((!S) || (id < 0)) || (id >= (int)MAX_PROGS)))
        return false;
    reap();
    return ((S->prog[id].used && (!S->prog[id].done)));
}
int sgx_prog_code(int id) {
    return (
        (((S && (id >= 0)) && (id < (int)MAX_PROGS)) ? S->prog[id].code : 0));
}
bool sgx_prog_suspend(int id) {
    if ((((!S) || (id <= 0)) || (id >= (int)MAX_PROGS)))
        return false;
    sgx_prog_t *g = (&S->prog[id]);
    if (((!g->used) || g->done))
        return false;
    bool any = false;
    for (unsigned i = 0; (i < MAX_TASKS); (i++)) {
        struct sgx_task *t = S->task[i];
        if (((!t) || (t->prog != g)))
            continue;
        if (t->on_core0) {
            if ((!c0task_is_dead(t->c0))) {
                c0task_suspend(t->c0);
                any = true;
            }
            continue;
        }
        if ((t->tcb.state != MB_T_DEAD)) {
            (void)mb_kill((&t->tcb), MB_SIGSTOP);
            any = true;
        }
    }
    if (any)
        g->suspended = true;
    return any;
}
bool sgx_prog_resume(int id) {
    if ((((!S) || (id <= 0)) || (id >= (int)MAX_PROGS)))
        return false;
    sgx_prog_t *g = (&S->prog[id]);
    if (((!g->used) || g->done))
        return false;
    bool any = false;
    for (unsigned i = 0; (i < MAX_TASKS); (i++)) {
        struct sgx_task *t = S->task[i];
        if (((!t) || (t->prog != g)))
            continue;
        if (t->on_core0) {
            if ((!c0task_is_dead(t->c0))) {
                c0task_resume(t->c0);
                any = true;
            }
            continue;
        }
        if ((t->tcb.state != MB_T_DEAD)) {
            (void)mb_kill((&t->tcb), MB_SIGCONT);
            any = true;
        }
    }
    g->suspended = false;
    return any;
}
bool sgx_prog_suspended(int id) {
    return (((((S && (id > 0)) && (id < (int)MAX_PROGS)) && S->prog[id].used) &&
             S->prog[id].suspended));
}
void sgx_prog_stop(int id) {
    if ((((!S) || (id < 0)) || (id >= (int)MAX_PROGS)))
        return;
    S->prog[id].stop_req = true;
    if (((id > 0) && S->prog[id].suspended))
        (void)sgx_prog_resume(id);
}
// シェルの子が止める頼みに答えない（API を呼ばないループの中など）: そのプログラムのタスクだけを SIGKILL する。
// sgx_force_stop は session の全部（シェルも）を止めるので、子には使えない（2026-11-02、段 3）
void sgx_prog_force_stop(int id) {
    if ((((!S) || (id <= 0)) || (id >= (int)MAX_PROGS)))
        return;
    S->prog[id].suspended = false;
    bool any = false;
    for (unsigned i = 0; (i < MAX_TASKS); (i++)) {
        struct sgx_task *t = S->task[i];
        if (((!t) || (t->prog != (&S->prog[id]))))
            continue;
        if (t->on_core0) {
            if ((!c0task_is_dead(t->c0))) {
                c0task_kill(t->c0);
                any = true;
            }
            continue;
        }
        if ((t->tcb.state != MB_T_DEAD)) {
            (void)mb_kill((&t->tcb), MB_SIGKILL);
            any = true;
        }
    }
    if (any)
        printf("[sgx] program %d did not stop: sent SIGKILL to its tasks\n",
               id);
}
// シェルの子の項番を返す。入口のタスクは task_entry の最後で done を立ててから終わるので、シェルが done を見て
// すぐ呼ぶと、まだ片づけ（cleaned）が済んでいないことがある。そのときは keep を下ろしておき、reap が片づけたときに返す
// （2026-11-06 の精査で直した。以前は何もせず、項番が keep のまま残って子を何回か走らせると始められなくなり得た）
void sgx_prog_release(int id) {
    if ((((!S) || (id <= 0)) || (id >= (int)MAX_PROGS)))
        return;
    sgx_prog_t *g = (&S->prog[id]);
    g->keep = false;
    if (g->cleaned)
        g->used = false;
}

// 止める頼みに答えないプログラム（API を呼ばないループの中など）を終わらせる（2026-10-31）: すべてのタスクに SIGKILL。
// ミューテックス（usb_lock も）を持っている間は、手放した直後に終わる（M33BEATOS の既定）。後片づけは reap / sgx_session_end
void sgx_force_stop(void) {
    if (((!S) || (!S->active)))
        return;
    for (unsigned i = 0; (i < MAX_TASKS); (i++)) {
        struct sgx_task *t = S->task[i];
        if ((!t))
            continue;
        if (t->on_core0) {
            if ((!c0task_is_dead(t->c0)))
                c0task_kill(t->c0);
            continue;
        }
        if ((t->tcb.state != MB_T_DEAD))
            (void)mb_kill((&t->tcb), MB_SIGKILL);
    }
    printf("[sgx] the program did not stop: sent SIGKILL to its tasks\n");
}
bool sgx_session_alive(void) {
    if (((!S) || (!S->active)))
        return false;
    reap();
    return (!S->prog[0].done);
}
int sgx_session_code(void) {
    return ((S ? S->prog[0].code : 0));
}
bool sgx_app_time(void) {
    if ((!S))
        return false;
    if (S->present_req) { // 2 枚の面: 描画が止まっている間に写す
        if (S->back)
            bm8_present_from(S->back);
        S->present_req = false;
    }
    if (S->page_flip_req) { // ABI 4.10: 表裏を入れ替えるだけ（コピーしない）
        (void)bm8_page_flip();
        S->page_flip_req = false;
    }
    stream_app_time();
    pcm_app_time();
    return S->active;
}
// 入口のプログラムが終わった（か、止めた）: ほかのプログラム・タスクにも止めてもらい、終わるのを待って全部を返す（アプリのタスク、アプリ時間の外）
void sgx_session_end(void) {
    if (((!S) || (!S->active)))
        return;
    if (ime_composing())
        ime_cancel(); // 未確定の字を残さない。候補の窓はテキスト面へ戻す（5.9）
    if (ime_sv)
        ime_sv->rows = 0;
    rbterm_set_cursor_hint(-1, 0);
    imecand_reset();
    imecand_set_out(NULL);
    for (unsigned k = 0; (k < MAX_PROGS); (k++))
        if (S->prog[k].used) {
            S->prog[k].stop_req = true;
            if (((k > 0) && S->prog[k].suspended))
                (void)sgx_prog_resume((int)k);
        }
    const uint64_t stop_until = ((time_us_64() + 2000000u));
    for (;;) { // 2 秒まで（待っている所・区切りで止まる）
        reap();
        bool any = false;
        for (unsigned i = 0; (i < MAX_TASKS); (i++))
            if (S->task[i])
                any = true;
        if (((!any) || (time_us_64() >= stop_until)))
            break;
        // 【2026-12-06】眠らずに読み書きを進める（ウォッチドッグもそこで撫でる）。ファイルの読み書きはアプリ時間に進むので、
        // 眠って待つと、書いている途中で止められたタスク（stress.sgx の I/O、op_mx を持って完了待ち）がいつまでも終わらず、
        // 下の待ち（20 秒）でも止まらずに "did not stop" で残り、次のセッションの memset で管理表（SRAM 340 B）と
        // スタック（PSRAM 16KB）が漏れた（起動の試しで LEAK、止めるのに 30 秒）。
        // アプリのループ全体（app_yield）は回さない: 中でプログラムの後片づけと遠隔コマンドが走り、この片づけの途中で
        // 次のプログラムが始まって、片づけ終わらない古いセッションと重なった（正常系の試しが 14 本落ちた）
        app_yield_io();
    }
    // 【2026-11-27】ミューテックスを持っている（待っている）タスクは消せない（mb_task_delete が断る）。USB のファイルの読み書きの途中で
    // 止められた stress.sgx の I/O のタスクが 2 秒で止まり切らず「did not stop」で残り、次のセッションの memset で S から外れて、
    // 置き場（"sgx task"）が残り、タスクも返したプログラムの置き場のコードを走り続けうる形になった。読み書きが終われば止まる所に来るので、
    // ミューテックスに関わっているタスクが残る間は、さらに 20 秒まで待つ
    // 止まらないタスクが、こちら（アプリのタスク）の持っているミューテックス（usb_lock など）を待っているなら、待つ間だけ手放す
    // （持ったまま待つと、相手はいつまでも止まる所に来られない）。終わったら同じ入れ子の数で持ち直す
    mb_mutex_t *lent = NULL;
    uint32_t lent_count = 0;
    for (unsigned w = 0; (w < 2000u); (w++)) {
        bool locked = false;
        for (unsigned i = 0; (i < MAX_TASKS); (i++)) {
            const struct sgx_task *t = S->task[i];
            if (((((!t) || t->on_core0) || (t->tcb.state == MB_T_DEAD)) ||
                 (!(t->tcb.owned || t->tcb.want))))
                continue;
            locked = true;
            mb_mutex_t *m = t->tcb.want;
            if (((m && (!lent)) && (m->owner == mb_self()))) {
                lent = m;
                lent_count = m->count;
                m->count = 1;
                (void)mb_mutex_unlock(m);
                printf(
                    "[sgx] task %s waits for %s held here: released it while the task stops\n",
                    t->name, (m->name ? m->name : "?"));
            }
        }
        if ((!locked))
            break;
        if ((w == 0u))
            printf("[sgx] waiting for a task that holds a lock to stop\n");
        reap();
        watchdog_update();
        (void)mb_sleep_us(10000);
    }
    if (lent) {
        while ((mb_mutex_lock(lent, 1000000) != MB_OK))
            watchdog_update();
        lent->count = lent_count;
    }
    for (unsigned i = 0; (i < MAX_TASKS);
         (i++)) { // 止まらなかったもの（ミューテックスを持っていれば消せない）
        struct sgx_task *t = S->task[i];
        if ((!t))
            continue;
        if (t->on_core0) {
            c0task_kill(t->c0);
            printf("[sgx] core0 task %s was stopped\n", t->name);
            task_free(i);
            continue;
        }
        if (((t->tcb.state != MB_T_DEAD) &&
             (mb_task_delete((&t->tcb)) != MB_OK))) {
            printf("[sgx] task %s did not stop\n", t->name);
            continue;
        }
        printf("[sgx] task %s was stopped\n", t->name);
        task_free(i);
    }
    for (unsigned k = 0; (k < MAX_PROGS); (k++)) {
        prog_cleanup((&S->prog[k]));
        S->prog[k].used = false;
    }
    if (sysdisk_work_active())
        sysdisk_work_abort(); // defrag の途中でプログラムが終わった: 作業場を返す
    S->active = false;
    full_text = false;
    rbterm_set_rows(RBTERM_ROWS);
    pcm_app_time(); // 流しを止める
    sndseq_end_all();
    music_stop(); // 音楽の口（ABI 4.4）: プログラムが終わったら止める
    if (snd_is_open())
        snd_close();
    for (unsigned i = 0; (i < MAX_SOCKETS); (i++))
        if (S->sock[i])
            sock_free(S->sock[i]); // Socket / TLS（ABI 1.7）
    back_free();
    a_fb_return();
    for (unsigned i = 0; (i < MAX_OBJS); (i++))
        if (S->obj[i].p)
            obj_free(S->obj[i].p);
    usbwatch_hold_drop = false;
    // exFAT・NTFS のキャッシュ（2MB）をもう一度返す（2026-12-06、意地悪テスト）。プログラムの間に開いたキャッシュは、
    // 上の端をプログラムの像が占めていたので真ん中に置かれ、終わったあとも PSRAM の空きを 2 つに割り、
    // ZMODEM で 2MB のファイルを受け取れなかった。次に開くとき上の端から取り直す
    fs_cache_release();
}
