// ファイラー。説明は filer.h。このファイルはフラッシュに置き、アプリ時間にだけ呼ぶ。
//
// 画面（80x30、2026-10-17 に作り直した。Rev01.001）:
//   0, 1   見出し（A1・A2）: カーソルの項目までのフルパス（ドライブ文字は白地に赤、名前は黄地に青。0 行目の左 56 桁から 1 行目の
//          80 桁へ続け、はみ出す分は出さない）。0 行目の右 24 桁は項目の数
//   2..5   見出しの続き（2026-10-24 に 2 行から 6 行にした。Rev01.034）: 2 ドライブ、3 フォルダの中身の数と大きさ・印、
//          4 カーソルの項目の属性と日時、5 日時と FB のページ
//   6, 26  空き（マウスで操作するときの布石。2026-10-24 ユーザー指示）
//   7..25  一覧（2列 x 19行 = 1ページ 38 項目。FD と同じく、左の列を上から下へ、次に右の列）
//   27     ファンクションキー（B1）: 左に F1〜F4、右に F9〜F12（各 8 桁、間に 1 桁）。Shift を押している間は Shift+F の表示
//   28     ファンクションキー（B2）: 真ん中に F5〜F8（F6 と F7 の間だけ 2 桁あける）。Shift を押している間は左に [SHIFT]
//   29     左: ZMODEM の進み（B3）。右: SGNANO FILER Rev01.049。ほかの知らせ・確かめ・名前の入力は窓（2026-10-24 ユーザー指示）
//   27〜29 行目の空きは紺地、ファンクションキーは下線つき（Rev01.002）。ファンクションキーとヘルプ（F1、6 ページ）は日本語（Rev01.003）
// ファイラーを直したら FILER_REV_MINOR（fchrome.h）を 1 つ上げる（2026-10-17 ユーザー指示。999 を越えたらそのとき考える）
// 一覧の背景は透過（FB の画像の上に重なる）。カーソルの行だけ背景を塗る。
#include "filer/fstr.h"
#include "app/strclip.h" // 切れてよい snprintf（2026-11-28、-Wformat-truncation）
#include "filer/ime.h"
#include "filer/imecand.h"
#include "filer/kbdcfg.h"
#include "filer/fassoc.h"
#include "filer/fmenu.h"
#include "filer/fdrvfix.h"
#include "filer/settings.h"
#include "filer/fstartup.h"
#include "filer/fwallpaper.h"
#include "python/pyrun.h"
#include "filer/filer.h"
#include "filer/filer_int.h"
#include "filer/fview.h"
#include "filer/fcopy.h"
#include "filer/fchrome.h"
#include "filer/ftree.h"
#include "filer/fjob.h"
#include "filer/fdel.h"
#include "filer/frender.h"
#include "filer/finstall.h"
#include "gfx/gfx_sys.h"
#include "filer/farc.h"
#include "storage/vimg.h"
#include "filer/fvgm.h"
#include "filer/fshot.h"
#if SGNANO_RUBY
#include "ruby/rbfs.h"
#endif
#include "filer/fsplit.h"
#include "filer/fja.h"
#include "filer/fcdviz.h"
#include "release.h"
#include "input/keycode.h"
#include "sgx/sgx.h"
#include "input/sgremote.h"
#include "input/usbfat.h"
#include "input/usbkbd.h"
#include "net/ecm.h"
#include "input/usbmsc.h"
#include "input/usbufi.h"
#include "input/usbpart.h"
#include "input/usbserial.h"
#include "storage/sysdisk.h"
#include "fs/fs_int.h"
#include "input/isofs.h"
#include "mem/appmem.h"
#include "mem/vmem.h"
#include "video/ddc.h"
#include "video/text.h"
#include "video/bitmap8.h"
#include "video/screen.h"
#include "video/vga.h"
#include "video/video.h"
#include "video/render.h"
#include "app/app.h"
#include "app/rtc.h"
#include "audio/audio.h"
#include "hardware/watchdog.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#if SGNANO_RUBY
#include "ruby/rbrun.h"
#include "ruby/rbpath.h"
#include "filer/fzm.h"
#endif

#define HEAD_ROWS 6u // 見出し（0〜5 行目、2026-10-24）
#define LIST_TOP 7u  // 一覧（上下の 6・26 行目は空き）
#define LIST_ROWS 19u
#define HELP_TOP 2u // ヘルプ（F1）は見出しの続きと一覧の上に重ねる（25 行）
#define HELP_ROWS 25u
#define ROW_B3 CH_ROW_B3
#define B3_LEFT CH_B3_LEFT // 29 行目の左の、知らせの欄（右は版の表示）
#define PAGE (LIST_ROWS * 2u)
#define COL_W 40u
#define NAME_CELLS 28u
#define USBEP_ENUM_WAIT_MS                                                     \
    10000u // U（EP 一覧の列挙し直し）の間隔は 10 秒（2026-11-19）

// 色（PC-98 の16色: 1 青 5 水 7 白 13 明水 14 明黄 15 明白）
#define C_TITLE TATTR(15, 1)
#define C_INFO (TATTR(13, 0) | TATTR_BG_TRANS)
#define C_FILE (TATTR(15, 0) | TATTR_BG_TRANS)
#define C_DIR (TATTR(14, 0) | TATTR_BG_TRANS)
#define C_CURSOR TATTR(0, 13)
#define C_EXT                                                                  \
    (TATTR(13, 0) |                                                            \
     TATTR_BG_TRANS) // 拡張子の欄（名前の欄の右端 3 桁、2026-10-05）
#define C_EXT_CUR TATTR(1, 13)
#define EXT_CELLS 3u
#define C_MSG TATTR(10, 1) // 29 行目の知らせ（紺地、2026-10-17）
#define C_BAR CH_C_BAR     // 27〜29 行目の空き: 紺地（2026-10-17）
#define C_BOX TATTR(15, 1)
#define C_HIDDEN                                                               \
    (TATTR(7, 0) |                                                             \
     TATTR_BG_TRANS) // 隠し・システムの印の付いた名前（2026-10-16）。灰色（8 はこのパレットでは黒で見えなかった）
#define C_ATTRLINE TATTR(7, 1)   // カーソルの項目の属性と日時の行（紺地）
#define C_HEAD_DIM TATTR(7, 1)   // 見出しの 4・5 行目（2026-10-24）
#define C_HEAD_MARK TATTR(10, 1) // 見出しの印の数（明るい赤）
#define C_DLG_TITLE TATTR(0, 13) // 窓の題の行（2026-10-24）
#define C_MSG_BOX TATTR(14, 1)   // 知らせの窓の文
#define C_DIM_BOX TATTR(7, 1)
#define C_NAME_FIELD TATTR(0, 15) // 名前の欄（白地に黒）
#define C_SEL TATTR(0, 15)        // 選んだ項目（白地に黒の反転、2026-10-18）
#define C_EXT_SEL TATTR(1, 15)

// ---- ドライブ ----
enum {
    DRV_MSC,
    DRV_FDD,
    DRV_CD,
    DRV_SYS,
    DRV_VFD,
    DRV_VCD
}; // SYS = システムのドライブ S:、VFD/VCD = 仮想イメージ（2026-12-06）
// USB ストレージは区画ごとに1つのドライブ（2026-10-09）。part = 区画の番号（0xFF = まだ調べている・区画が無い）
typedef struct {
    uint8_t kind, idx;
    uint16_t vid, pid;
    bool ready;
    uint32_t blocks, bsize;
    uint8_t part, nparts, pfs, scheme;
    uint32_t plba;
    uint64_t psecs;
    char letter;
    bool fixed, scan;
} drive_t;            // letter: 振った文字（2026-11-16、固定は fdrvfix）
#define DRIVE_MAX 20u // ドライブ文字は A: から T: まで（選択画面に収まる数）
#define PART_NONE 0xFFu
// 【2026-10-10】大きい状態（約 1.6KB）は PSRAM に置く（filer_init で取る）。ファイラーの画面とキーはアプリ時間にしか動かないので
// PSRAM へ書いてよい（CLAUDE.md の「PSRAM への書き込み」）。渡す先（fsrc_stream など）はその場でパスを写す。SRAM はテスト用アプリが使い切っている
typedef struct {
    drive_t drives[DRIVE_MAX];
    char path[256]; // ドライブの中のフォルダ（"" = ルート、"A/B"）
    char select_after
        [128]; // 一覧を読み直したら、この名前にカーソルを置く（上のフォルダへ戻ったとき・ビュアーから戻ったとき）
    char assoc_prog
        [200]; // 対応表で起動するプログラムと引数（2026-11-06、open_by_type。rb_open が写すまで）
    char assoc_args[FASSOC_ARGS][200];
    char cmd_name[132],
        cmd_abs
            [400]; // コンテキストメニューの ?: 打ち直す間の項目の名前と絶対パス（2026-11-16）
    struct {
        bool on;
        int cur;
        drive_t drv;
        bool autosel, ready;
        char dir[256];
        char sel[128];
    } assoc_back; // 走らせたあと元のフォルダへ戻る
    char name_buf
        [320]; // 打った名前（コンテキストメニューの ? ではコマンドの行。2026-11-16 に 200 -> 320）。終わったあとは、作った・消した・写したファイルの名前（一覧を読み直したらカーソルを置く）
    char open_full[256 + 260]; // 開くファイルのパス（open_file）
    uint32_t toc_start[100];
    uint8_t marks
        [FILER_ENT_MAX /
         8u]; // Space で付けた印（一覧の項目の番号ごとに 1 ビット、2026-10-24）
} filer_ps_t;
static filer_ps_t *PS;
#define drives (PS->drives)
#define path (PS->path)
#define select_after (PS->select_after)
#define assoc_back (PS->assoc_back)
#define name_buf (PS->name_buf)
#define toc_start (PS->toc_start)
#define marks (PS->marks)
static unsigned n_drives;
static int cur = -1; // drives[] の添字（-1 = 選んでいない）
static bool
    cur_auto; // cur はファイラーが自分で選んだ（使う人がドライブを選ぶ・フォルダに入ると下ろす。2026-10-24）
static drive_t cur_drv; // 選んでいるドライブ（抜かれたかを見るため）

// ---- 状態 ----
static unsigned select_idx; // 名前が見つからなければ（消えた）この番号に置く
// ファイルの新規作成（2026-10-09、N）: 名前を打つ欄
static bool name_input;
static unsigned name_len;
static unsigned
    name_cur; // 名前の欄のカーソル（バイトの位置。2026-11-16: 好きな所へ動かして直せるように）
static unsigned name_next(unsigned i);
static bool
    name_dir; // 名前の欄はフォルダを作るため（K、2026-10-18。false = 新しいファイル）
static bool
    name_ren; // 名前の欄は名前の変更（W、2026-10-23。元は fl の op_k 番）
static bool
    name_cmd; // 名前の欄はコンテキストメニューの ? のコマンドの行（2026-11-16）
static bool
    name_arc; // 名前の欄は作る書庫の名前（2026-11-17、コンテキストメニューの @zip など）
static int arc_kind;
static arc_fmt_t arc_method;
static bool
    name_time; // 名前の欄は時刻を合わせる窓（起動のとき NTP で合わなかった。2026-11-16）
static bool cmd_popup; // そのコマンドを ! の窓で走らせる
static bool
    pick_move; // 行き先を選ぶ窓を出しているのは移動のため（2026-10-18、false = コピー）
static uint8_t
    pick_map[FTREE_DRIVES]; // 行き先を選ぶ窓のドライブ -> drives[] の添字
// ツリーを開く前に本体一覧を返すので、コピー元の項目をここへ控える（PSRAM。2026-10-29）
static fjob_item_t *job_items;
static char *job_pool;
static unsigned job_n;
static bool job_pending;
static unsigned
    op_k; // 消す・写すファイル（fl の番号。確かめている間は一覧を読み直さない）
static bool
    del_confirm; // Del の確認を待っている（窓、2026-10-24。y か「はい」で消す）
static unsigned del_sel =
    1; // 確かめの窓で選んでいるボタン（0 はい・1 いいえ。開いたときはいいえ）
static unsigned del_count; // 消す項目の数（印・範囲。2026-11-09）
static bool del_has_dir;   // その中にフォルダがある（中身ごと消す）
static const char *wr_what =
    "created"; // 書き込みが終わったときの知らせ（作った・消した）
static bool
    fb_was_visible; // 書いている間は FB を隠す（書き込みのコードはフラッシュで、アプリ時間の外で走るため）
static uint32_t rescan_lba =
    UINT32_MAX; // 区画を調べ直した: 調べ終えたら、この位置の区画へ戻る（無ければ最初の FAT の区画）
static bool want_list, list_valid, cur_ready;
static unsigned cursor, top;
static int sel_anchor =
    -1; // 範囲選びの起点（-1 = 選んでいない）。起点からカーソルまでを選ぶ（Shift+カーソルキー、2026-10-18）
static bool in_sel(unsigned i); // i 番目の項目を選んでいるか（下で）
static bool sel_active(void);
static unsigned
    n_marks; // 印の付いた項目の数（Space、2026-10-24）。コピー・移動は印の付いたものを処理する
static uint64_t
    mark_bytes; // 印の付いたファイルの大きさの合計（見出しの 3 行目）
static uint32_t fl_size_of(unsigned e);
static bool is_marked(unsigned e) {
    return (((e < FILER_ENT_MAX) && ((marks[(e >> 3)] >> (e & 7u)) & 1u)));
}
static void mark_set(unsigned e, bool on) {
    if (((e >= FILER_ENT_MAX) || (is_marked(e) == on)))
        return;
    marks[(e >> 3)] ^= (uint8_t)(1u << (e & 7u));
    if (on) {
        n_marks++;
        mark_bytes += fl_size_of(e);
    } else {
        n_marks--;
        mark_bytes -= fl_size_of(e);
    }
}
static void marks_clear(void) {
    memset(marks, 0, sizeof marks);
    n_marks = 0;
    mark_bytes = 0;
}
static bool show_help, drive_menu, dirty;
static uint64_t
    sys_free_cache; // S: の空き（2026-11-02。1 秒ごとに数え直す。USB は数えない）
static bool sys_free_ok;
static bool show_attr; // テキスト面の属性の見本（Shift+F1、2026-10-10）
static uint8_t
    attr_page; // そのページ（0 = 属性と色、1 = 左・右ライン、2 = 倍角の複合。左右で替える）
static bool show_edid; // モニタの EDID（Shift+F4、2026-10-10）
static bool
    show_usbep; // USB の割り込みエンドポイント 15 本と機器（F8、2026-10-10）
static unsigned usbep_log =
    15; // 開いたとき、使っている EP をログにも 1 フレームに 1 本ずつ出す（ログの溜めがあふれないように）
static uint32_t
    usbep_enum_ms; // 最後に U で列挙し直した時刻（10 秒あける。2026-11-19）
static bool held;  // 画面を描かない（起動時のバナーの間）
static bool
    reboot_menu; // 再起動の確かめ（Shift+F12 / Ctrl+Alt+Del、2026-10-10 / 2026-10-28）
static bool fsck_menu; // S: の検査の窓（Shift+F10、2026-11-13 ユーザー指示）
static uint8_t
    fsck_stage; // 0 = 誤り無し、1 = 誤りあり（直すか聞く）、2 = 直した、3 = 直せなかった
static int fsck_sel = 1; // 0 = 修復する、1 = やめる
static sysdisk_check_t fsck_res;
static bool
    settings_menu; // 設定の窓（Alt+F8、2026-10-25。2026-11-16 に Ctrl+Alt+F11 から移した）: 表示の言語・IME・キーボードロケール
static bool
    settings_dirty; // 設定の窓だけを描き直す（全体を消さない。ちらつき防止）
static bool usbep_dirty; // EP 一覧だけを描き直す（全体を消さない）
static bool
    ctx_menu; // コンテキストメニュー（メニューキー / Ctrl+Enter、2026-11-14。中身は fmenu.c）
static bool ctx_dirty; // その窓だけを描き直す
static uint8_t ctx_idx[FMENU_ITEMS];
static unsigned ctx_n, ctx_sel, ctx_x, ctx_y, ctx_w;
static void draw_ctx_menu(void);
static bool
    drive_dirty; // ドライブの一覧だけを描き直す（全体を消さない。2026-11-05）
static bool
    fkey_dirty; // ファンクションキーの行だけを描き直す（修飾キーの表示。2026-11-05）
static unsigned
    settings_level; // 0 = 上の面、1 = 表示の言語、2 = IME、3 = キーボードロケール、4 = 壁紙、5 = 壁紙の減光
static unsigned settings_top_sel; // 上の面の選択
static unsigned settings_sel;     // 表示の言語の選択
static unsigned settings_ime_sel; // IME の言語の選択
static unsigned settings_kbd_sel; // キーボードロケールの選択
static unsigned settings_wp_sel;  // 壁紙操作の選択
static unsigned settings_dim_sel; // 壁紙減光度合いの選択（0..10 = 0%..100%）
static bool attr_menu;            // 属性を変える窓（A、2026-10-16）
static uint8_t attr_bits,
    attr_sel; // 窓の中の印（USBFAT_ATTR_CHANGE の分）と、選んでいる行
static int reboot_sel =
    1; // 0 = 再起動、1 = キャンセル（開いたときはキャンセル）
enum {
    VIEW_NONE,
    VIEW_IMAGE,
    VIEW_TEXT,
    VIEW_CDPLAY,
    VIEW_ATA,
    VIEW_ADC,
    VIEW_CLOCK,
    VIEW_EDIT,
    VIEW_RUBY
};
static unsigned cd_track_no; // 鳴らしているトラック（0 始まり）
static bool cd_mode7;        // CD の画面をモード 7 にしている（2026-10-30）
static bool cd_help;         // CD のスペクトログラムの凡例（F1、2026-11-10）
static screen_mode_t cd_prev_mode; // その前の画面モード
static void release_bufs(void);
static void draw_cd_screen(void);
static void draw_cd_help(void);
static void cd_mode7_stop(void);
static int view; // いま開いているビュアー
static bool
    relist_after_view; // ビュアーのために一覧の置き場を返した（戻ったら読み直す）
static bool
    smf_relist; // SMF の窓のために一覧の置き場を返した（閉じたら読み直す。2026-11-01）
static bool vgm_relist; // VGM プレイヤー（2026-11-09）
static bool msg_dirty;  // 知らせの行だけ描き直す
static uint32_t
    list_retry_at; // 一覧に失敗したら、この時刻（ms）に読み直す（0 = しない）
static unsigned list_retries;
#define LIST_RETRY_MS 500u
#define LIST_RETRY_MAX                                                         \
    5u // マウントの直後は「塞がっている」で失敗することがある
static int part_a = -1,
           part_b = -1; // カーソルの移動で描き直す2項目（同じページの中だけ）
#define FULL_DRAW_US                                                           \
    1000u // 全体の描き直しに要るアプリ時間の残り（実測 約 0.8ms）
static unsigned menu_cur;
static char msg[TEXT_COLS + 1];
static uint8_t toc_audio[13];
static unsigned toc_n;
static bool have_bufs;
static void *
    compose; // テキスト面の下書き（TEXT_COMPOSE_BYTES。SRAM が細いときは PSRAM）
static bool compose_psram;

// CD: データのトラックがあればファイルの一覧（ISO9660）、無ければ（音楽 CD）トラックの一覧（2026-10-05）
static bool cd_is_data(void) {
    for (unsigned t = 0; (t < toc_n); (t++))
        if ((!((toc_audio[(t / 8u)] >> (t % 8u)) & 1u)))
            return true;
    return false;
}
static bool cd_tracks(void) {
    return ((((cur >= 0) && (drives[cur].kind == DRV_CD)) && (!cd_is_data())));
}

static bool same_device(const drive_t *a, const drive_t *b) {
    return (
        ((((a->kind == b->kind) && (a->idx == b->idx)) && (a->vid == b->vid)) &&
         (a->pid == b->pid)));
}
static bool same_drive(const drive_t *a, const drive_t *b) {
    return (
        ((same_device(a, b) && (a->part == b->part)) && (a->plba == b->plba)));
}

// 知らせ（2026-10-24 から窓で。ZMODEM の進みだけ 29 行目）。何かキーで消える。MSG_SHOW_MS が 0 でなければ、その時間でも消える
// （進みの知らせは書き直すたびに延びる）。いまはキーを押すまで残す（2026-10-24 ユーザー指示: 使ってみて決める）
#define MSG_SHOW_MS 0u
static uint32_t msg_ms; // 知らせを出した・書き直した時刻
static bool msg_box;    // 知らせの窓を出している（消すときは全体を描き直す）
static void msg_touch(void) {
    msg_ms = to_ms_since_boot(get_absolute_time());
    msg_dirty = true;
}
static void set_msg(const char *m) {
    snprintf_clip(msg, sizeof msg, "%s", m);
    msg_ms = to_ms_since_boot(get_absolute_time());
    dirty = true;
}

// 文字を振る（2026-11-16、積み残し #81）: 固定した機器（fdrvfix）は決めた文字、残りは A から順に、S と固定に使っている文字を飛ばす。
// 振ったあと文字の順に並べる（ドライブの窓も文字の順）
static const char *drive_serial(const drive_t *d) {
    if ((d->kind == DRV_MSC)) {
        const usbmsc_t *m = usbmsc_get(d->idx);
        return ((m ? usbserial_get(m->daddr, d->vid, d->pid) : NULL));
    }
    usbufi_drive_t u;
    return ((usbufi_drive(d->idx, (&u)) ? usbserial_get(u.daddr, d->vid, d->pid)
                                        : NULL));
}
static void assign_letters(drive_t *nd, unsigned n) {
    uint32_t used = ((1u << ('S' - 'A')));
    for (unsigned i = 0; (i < n); (i++)) {
        drive_t *d = (&nd[i]);
        d->letter = 0;
        d->fixed = false;
        if ((d->kind == DRV_SYS)) {
            d->letter = 'S';
            continue;
        }
        if (((d->kind == DRV_VFD) || (d->kind == DRV_VCD))) {
            continue; // 仮想ドライブは固定せず空き文字を振る（2026-12-06）
        }
        const char lt = fdrvfix_match(
            d->kind, d->vid, d->pid, drive_serial(d), d->blocks,
            ((d->part == PART_NONE) ? FDRVFIX_PART_ANY : d->part));
        if ((lt && (!(used & (1u << (lt - 'A')))))) {
            d->letter = lt;
            d->fixed = true;
            used |= ((1u << (lt - 'A')));
        }
    }
    for (char c = 'A'; (c <= 'Z'); (c++))
        if (fdrvfix_reserved(c))
            used |=
                ((1u << (c - 'A'))); // つながっていない固定の文字も空けておく
    char next = 'A';
    for (unsigned i = 0; (i < n); (i++)) {
        if (nd[i].letter)
            continue;
        while (((next <= 'Z') && (used & (1u << (next - 'A')))))
            next++;
        nd[i].letter = (((next <= 'Z') ? next : '?'));
        if ((next <= 'Z'))
            used |= ((1u << (next - 'A')));
    }
    static uint32_t
        note_ms; // 書き足しの確かめは 1 秒に 1 回（表を全部引くので。2026-11-16、もっさりの直し）
    const uint32_t note_now = to_ms_since_boot(get_absolute_time());
    const bool note_due = (((uint32_t)(note_now - note_ms) >= 1000u));
    if (note_due)
        note_ms = note_now;
    for (
        unsigned i = 0; (note_due && (i < n));
        (i++)) { // 見かけた区画を表に無効で書き足す（2026-11-16、ユーザー指示。区画を調べている間とシリアルを読む前は待つ）
        const drive_t *d = (&nd[i]);
        if ((((((d->kind == DRV_SYS) || (d->kind == DRV_VFD)) ||
               (d->kind == DRV_VCD)) ||
              d->scan) ||
             (d->letter == '?')) ||
            (!d->blocks))
            continue; // 容量を読む前（0）は待つ（2026-11-16）
        const char *ser = drive_serial(d);
        if ((!ser))
            continue;
        fdrvfix_t f;
        memset((&f), 0, sizeof f);
        f.letter = d->letter;
        f.kind = d->kind;
        f.vid = d->vid;
        f.pid = d->pid;
        f.part = (((d->part == PART_NONE) ? FDRVFIX_PART_ANY : d->part));
        f.blocks = d->blocks;
        snprintf(f.serial, sizeof f.serial, "%s", ser);
        fdrvfix_note((&f));
    }
    for (unsigned i = 1; (i < n);
         (i++)) { // 文字の順に（挿入の並べ替え。数が少ない）
        drive_t t = nd[i];
        unsigned j = i;
        while ((j && (nd[(j - 1u)].letter > t.letter))) {
            nd[j] = nd[(j - 1u)];
            j--;
        }
        nd[j] = t;
    }
}

// つながっているドライブを数え直す（USB メモリ -> フロッピー -> CD の順に集め、文字を振って文字の順に並べる）
static void scan_drives(void) {
    drive_t nd[DRIVE_MAX];
    unsigned n = 0;
    memset(nd, 0, sizeof nd); // memcmp で比べるので、詰め物も 0 に
    for (unsigned i = 0; ((i < USBMSC_MAX) && (n < (DRIVE_MAX - 1u)));
         (i++)) { // 最後の 1 つは S: のため
        const usbmsc_t *m = usbmsc_get(i);
        if (((!m) || (!m->connected)))
            continue;
        drive_t base;
        memset((&base), 0, sizeof base);
        base.kind = DRV_MSC;
        base.idx = (uint8_t)i;
        base.vid = m->vid;
        base.pid = m->pid;
        base.blocks = m->block_count;
        base.bsize = m->block_size;
        base.part = PART_NONE;
        base.pfs = PFS_UNKNOWN;
        base.scheme = PSCHEME_NONE;
        const usbpart_t *pt;
        uint8_t scheme;
        const int np = usbpart_get(i, (&pt), (&scheme));
        if ((np <= 0)) {
            base.scan = ((np < 0));
            nd[(n++)] = base;
            continue;
        } // 調べている（-1）か、区画が無い（0）: 1つだけ出して、読まない
        for (int k = 0; ((k < np) && (n < (DRIVE_MAX - 1u)));
             (k++)) { // 区画ごとに1つのドライブ
            drive_t d = base;
            d.part = (uint8_t)k;
            d.nparts = (uint8_t)np;
            d.pfs = pt[k].fs;
            d.scheme = scheme;
            d.plba = pt[k].lba;
            d.psecs = pt[k].sectors;
            d.ready = ((usbmsc_secs512(m) !=
                        0)); // MO（2048 B/セクタ）も（2026-10-17）
            nd[(n++)] = d;
        }
    }
    for (unsigned i = 0; ((i < 2) && (n < (DRIVE_MAX - 1u))); (i++)) {
        usbufi_drive_t u;
        if ((!usbufi_drive(i, (&u))))
            continue;
        drive_t d;
        memset((&d), 0, sizeof d);
        d.kind = ((u.optical ? DRV_CD : DRV_FDD));
        d.idx = (uint8_t)i;
        d.vid = u.vid;
        d.pid = u.pid;
        d.ready = u.ready;
        d.blocks = u.blocks;
        d.bsize = u.block_size;
        d.part = PART_NONE;
        nd[(n++)] = d;
    }
    { // システムのドライブ S:（2026-10-24）。USB に何も無ければこれだけ
        drive_t d;
        memset((&d), 0, sizeof d);
        d.kind = DRV_SYS;
        d.idx = (uint8_t)USBFAT_SYS;
        d.ready = sysdisk_ready();
        d.blocks = SYSDISK_SECTORS;
        d.bsize = 512u;
        d.part = PART_NONE;
        d.pfs = PFS_FAT12;
        d.plba = 0;
        nd[(n++)] = d;
    }
    // 仮想ドライブ（FDD / CD-ROM イメージ、2026-12-06）
    for (unsigned i = 0u; ((i < VIMG_MAX) && (n < DRIVE_MAX)); (i++)) {
        vimg_status_t st;
        if ((!vimg_get(i, (&st)))) {
            continue;
        }
        drive_t d;
        memset((&d), 0, sizeof d);
        d.kind = (st.is_cd ? DRV_VCD : DRV_VFD);
        d.idx = (st.is_cd ? (uint8_t)i : (uint8_t)(USBFAT_VIMG_BASE + i));
        d.ready = true;
        d.blocks = st.blocks;
        d.bsize = st.block_size;
        d.part = PART_NONE;
        d.pfs = (st.is_cd ? PFS_UNKNOWN : PFS_FAT12);
        d.plba = 0u;
        nd[(n++)] = d;
    }
    assign_letters(nd, n);
    if (((n != n_drives) || memcmp(nd, drives, (n * sizeof nd[0])))) {
        memcpy(drives, nd, (n * sizeof nd[0]));
        n_drives = n;
        dirty = true;
        drive_dirty = true;
        fwp_on_drive_change();
    }
    // 選んでいたドライブがまだあるか
    int found = -1;
    if ((cur >= 0))
        for (unsigned i = 0; (i < n_drives); (i++))
            if (same_drive((&drives[i]), (&cur_drv))) {
                found = (int)i;
                break;
            }
    if (((((cur >= 0) && (found < 0)) && (cur_drv.kind == DRV_MSC)) &&
         (cur_drv.part == PART_NONE))) {
        // 区画を調べ終えた: 調べ直す前と同じ位置の区画、無ければ同じ機器の最初の FAT の区画（無ければ最初の区画）へ移る
        for (unsigned i = 0; (i < n_drives); (i++))
            if (((same_device((&drives[i]), (&cur_drv)) &&
                  (drives[i].part != PART_NONE)) &&
                 (drives[i].plba == rescan_lba))) {
                found = (int)i;
                break;
            }
        if ((found < 0))
            for (unsigned i = 0; (i < n_drives); (i++))
                if ((same_device((&drives[i]), (&cur_drv)) &&
                     ((found < 0) || ((!usbpart_is_fat(drives[found].pfs)) &&
                                      usbpart_is_fat(drives[i].pfs)))))
                    found = (int)i;
        if (((found >= 0) && (drives[found].part != PART_NONE)))
            rescan_lba = UINT32_MAX;
        if ((found >= 0)) {
            cur_drv = drives[found];
            path[0] = 0;
            cursor = ((top = 0));
            want_list = true;
            cur_ready = false;
            list_valid = false;
            dirty = true;
        }
    }
    if (((cur >= 0) && (found < 0))) { // 抜かれた
        cur = -1;
        list_valid = false;
        toc_n = 0;
        path[0] = 0;
        set_msg("the drive went away");
    } else
        cur = found;
    if (((cur < 0) && n_drives)) {
        // 起動の最初のドライブは S:（内蔵）を最優先にする（2026-12-01 ユーザー指示）。
        // S: が準備できていなければ、準備のできている最初の USB などのドライブ。
        // どれも準備できていなければ選ばない（ドライブ無しの画面）。S: に居る間に
        // USB が見えても、勝手にそちらへは移らない。
        int pick = -1;
        for (unsigned i = 0; (i < n_drives); (i++))
            if (((drives[i].kind == DRV_SYS) && drives[i].ready)) {
                pick = (int)i;
                break;
            }
        if ((pick < 0))
            for (unsigned i = 0; (i < n_drives); (i++))
                if (drives[i].ready) {
                    pick = (int)i;
                    break;
                }
        if ((pick >= 0)) {
            cur = pick;
            cur_drv = drives[pick];
            path[0] = 0;
            cursor = ((top = 0));
            list_retries = 0;
            want_list = true;
            cur_ready = false;
            list_valid = false;
            dirty = true;
            cur_auto = true;
        }
    }
    if ((cur >= 0)) { // 準備ができた（フロッピーを入れた・CD を入れた）
        const bool r = drives[cur].ready;
        if ((r && (!cur_ready)))
            want_list = true;
        if (((!r) && cur_ready)) {
            list_valid = false;
            toc_n = 0;
            dirty = true;
        }
        cur_ready = r;
    }
}

// ドライブ文字（2026-10-24 から S: はシステムのドライブに決め、USB のドライブは A から順に S を飛ばす）
// 【2026-11-16】文字は assign_letters が振ったもの（固定 -> 決めた文字）
static char drive_letter(unsigned i) {
    if ((i < n_drives))
        return drives[i].letter;
    return '?';
}
static int drive_index(char letter) { // 文字 -> drives[] の番号（無ければ -1）
    if (((letter >= 'a') && (letter <= 'z')))
        letter = (char)(letter - 32);
    for (unsigned i = 0; (i < n_drives); (i++))
        if ((drive_letter(i) == letter))
            return (int)i;
    return -1;
}

// ---- Ruby のファイル操作のための口（2026-10-11、SPEC_rubyfile.md）。Ruby の実行の中（モード1）から呼ばれる ----
bool filer_drive_lookup(char letter, filer_drive_t *out) {
    const int di = drive_index(letter);
    if ((di < 0))
        return false;
    const drive_t *d = (&drives[di]);
    memset(out, 0, sizeof *out);
    out->ready = d->ready;
    out->msc = d->idx;
    out->plba = d->plba;
    if ((d->kind == DRV_FDD))
        out->type = FDRV_FAT_FLOPPY;
    else if ((d->kind == DRV_CD))
        out->type = FDRV_ISO;
    else if ((d->kind == DRV_VCD)) {
        out->type = FDRV_ISO;
        out->msc = (uint8_t)(USBFAT_VIMG_BASE + d->idx);
    } else if ((d->kind == DRV_VFD)) {
        out->type = FDRV_FAT_MSC;
        out->msc = d->idx;
        out->plba = 0u;
    } else if ((d->pfs == PFS_EXFAT))
        out->type = FDRV_EXFAT;
    else if ((d->pfs == PFS_NTFS))
        out->type = FDRV_NTFS;
    else if (usbpart_is_fat(d->pfs))
        out->type = FDRV_FAT_MSC;
    else
        out->type = FDRV_OTHER;
    return true;
}

static volatile bool relist_req;
static volatile bool redraw_req;
void filer_request_relist(void) {
    relist_req = true;
}
void filer_refresh_drives(void) {
    scan_drives();
}
void filer_request_redraw(void) {
    redraw_req = true;
}
bool filer_list_busy(void) {
    return fl.busy;
}

void filer_cwd(char *buf, unsigned n) {
    if ((cur < 0)) {
        if (n)
            buf[0] = 0;
        return;
    }
    snprintf(buf, n, "%c:/%s", drive_letter((unsigned)cur), path);
}
void filer_state(char *out, unsigned n) {
    if (((!out) || (!n)))
        return;
    snprintf(
        out, n,
        "view=%d ftask=%d editor=%d list=%d busy=%d n=%u cursor=%u top=%u path=%s name=%d settings=%d level=%u usbep=%d help=%d drives=%d attr=%d del=%d reboot=%d msgbox=%d ime=%d lang=%s msg=%s",
        (int)view, (filer_task_active() ? 1 : 0), (fedit_active() ? 1 : 0),
        (list_valid ? 1 : 0), (fl.busy ? 1 : 0), fl.lst.n, cursor, top, path,
        (name_input ? 1 : 0), (settings_menu ? 1 : 0), settings_level,
        (show_usbep ? 1 : 0), (show_help ? 1 : 0), (drive_menu ? 1 : 0),
        (attr_menu ? 1 : 0), (del_confirm ? 1 : 0), (reboot_menu ? 1 : 0),
        (msg_box ? 1 : 0), ime_mode(), ime_language_code(), msg);
}

static void drive_desc(const drive_t *d, char *out, unsigned n) {
    const uint64_t bytes = (((uint64_t)d->blocks * d->bsize));
    const unsigned mb = (unsigned)(bytes / 1000000u);
    switch (d->kind) {
    case DRV_MSC: {
        const usbmsc_t *m = usbmsc_get(d->idx);
        if ((d->part ==
             PART_NONE)) { // 区画をまだ調べている（または区画が無い）
            snprintf(
                out, n, "USB %s %s  %u.%u GB  (%s)", (m ? m->vendor : ""),
                (m ? m->product : ""), (mb / 1000u), ((mb / 100u) % 10u),
                (usbpart_busy() ? "reading partitions..." : "no partition"));
            break;
        }
        const unsigned pmb = (unsigned)((d->psecs * 512u) / 1000000u);
        const usbpart_t *pt;
        uint8_t scheme;
        const char *label =
            (((usbpart_get(d->idx, (&pt), (&scheme)) > (int)d->part)
                  ? pt[d->part].label
                  : ""));
        char where[16];
        if ((d->scheme == PSCHEME_NONE))
            snprintf(where, sizeof where, "whole");
        else
            snprintf(where, sizeof where, "%s %u/%u",
                     ((d->scheme == PSCHEME_GPT) ? "GPT" : "MBR"),
                     (d->part + 1u), d->nparts);
        snprintf_clip(out, n, "USB %s %s  %s  %s%s%s%s  %u.%u GB",
                      (m ? m->vendor : ""), (m ? m->product : ""), where,
                      usbpart_fs_name(d->pfs), (label[0] ? " \"" : ""), label,
                      (label[0] ? "\"" : ""), (pmb / 1000u),
                      ((pmb / 100u) % 10u));
        break;
    }
    case DRV_SYS: {
        char freebuf[32] = "";
        if (sys_free_ok) {
            if ((sys_free_cache < (1024u * 1024u)))
                snprintf(freebuf, sizeof freebuf, "  %lu KB free",
                         (unsigned long)((sys_free_cache + 1023u) / 1024u));
            else
                snprintf(
                    freebuf, sizeof freebuf, "  %lu.%lu MB free",
                    (unsigned long)(sys_free_cache >> 20),
                    (unsigned long)(((sys_free_cache & 0xFFFFFu) * 10u) >> 20));
        }
        snprintf(out, n, "System  built-in flash  4 MB  FAT12%s%s",
                 (d->ready ? "" : "  (not ready)"), freebuf);
        break;
    }
    case DRV_FDD:
        if (d->ready)
            snprintf(out, n, "USB floppy  %04X:%04X  %lu KB", d->vid, d->pid,
                     (unsigned long)(bytes / 1024u));
        else
            snprintf(out, n, "USB floppy  %04X:%04X  (no disk)", d->vid,
                     d->pid);
        break;
    case DRV_VFD: {
        vimg_status_t st;
        if (vimg_get((unsigned)(d->idx - USBFAT_VIMG_BASE), (&st))) {
            const char *bn = strrchr(st.img_path, '/');
            snprintf_clip(out, n, "Virtual FDD  %s  %lu KB  (%s)  %s",
                          vimg_fmt_name(st.fmt),
                          (unsigned long)(bytes / 1024u),
                          (st.read_only ? "RO" : (st.dirty ? "RW*" : "RW")),
                          (bn ? (bn + 1) : st.img_path));
        } else {
            snprintf(out, n, "Virtual FDD");
        }
        break;
    }
    case DRV_VCD: {
        vimg_status_t st;
        if (vimg_get(d->idx, (&st))) {
            const char *bn = strrchr(st.img_path, '/');
            snprintf_clip(out, n, "Virtual CD  %s  %u MB  ISO9660  %s",
                          vimg_fmt_name(st.fmt), mb,
                          (bn ? (bn + 1) : st.img_path));
        } else {
            snprintf(out, n, "Virtual CD");
        }
        break;
    }
    default:
        if (d->ready)
            snprintf(out, n, "CD/DVD  %04X:%04X  %u MB  %u tracks%s", d->vid,
                     d->pid, mb, toc_n,
                     ((toc_n && cd_is_data()) ? "  (data: ISO9660)" : ""));
        else
            snprintf(out, n, "CD/DVD  %04X:%04X  (no disc)", d->vid, d->pid);
        break;
    }
}

// USB ストレージの区画を調べ直す（F5・一覧の失敗・時間切れ。2026-10-09）。中の HDD を入れ替えた・電源を切った USB-SATA 変換器は
// つながったままなので、機器が外れた扱いにならず、区画と容量がマウントのときのまま残っていた
static void rescan_partitions(void) {
    if (((cur < 0) || (drives[cur].kind != DRV_MSC)))
        return;
    usbfat_forget_mount(); // 中の HDD を入れ替えたかもしれない: 形を読み直す（2026-11-08）
    rescan_lba =
        (((drives[cur].part != PART_NONE) ? drives[cur].plba : UINT32_MAX));
    usbpart_rescan(drives[cur].idx);
    cur_drv.part = PART_NONE;
    cur_drv.plba = 0; // 調べ終えたら scan_drives が区画を選び直す
    path[0] = 0;
    cursor = ((top = 0));
    select_after[0] = 0;
    list_valid = false;
    list_retries = 0;
    list_retry_at = 0;
    want_list = false;
    set_msg("reading the partitions again...");
    dirty = true;
}

// ---- 一覧 ----
// 一覧の 3 つの置き場は SRAM のコンパクションで動かせる（2026-11-03）。動いたら appmem の記録と
// ファイラーのポインタを直す。動かすのはファイラーのタスクが安全点にいるときだけ。
static void list_buf_moved(void *p, void *user) {
    void **slot = user;
    if (app_move((*slot), p))
        *slot = p;
}

static bool alloc_bufs(void) {
    if (have_bufs)
        return true;
    // ふつうは 512 件・名前 8KB（2026-11-09: USB の受け場 4KB と fat names 2.3KB を先に取るので、24KB では足りない）。
    // 取れなければ件数と名前の置き場を段階的に落として、細かい空きでも一覧を出せるようにする
    static const struct {
        uint16_t ents;
        uint16_t pool_kb;
    } sizes[] = {
        {FILER_ENT_MAX, 8}, {256, 8}, {256, 4}, {128, 4}, {64, 2},
    };
    bool compacted = false;
    for (unsigned i = 0; (i < (sizeof sizes / sizeof sizes[0])); (i++)) {
        const unsigned ents = sizes[i].ents,
                       pool = (((unsigned)sizes[i].pool_kb * 1024u));
        for (;;) {
            fl.lst.ents =
                app_alloc((ents * sizeof(usbfat_dirent_t)), 4, "filer entries");
            // 【2026-11-18】名前の置き場は PSRAM へ。SRAM の最大の空きが 17,740 B でも、entries（10,244 B）と
            // order（1,028 B）だけなら入る（以前は names 8,196 B も SRAM に取り、合計 18,440 B で入らず、
            // 256 件へ落ちていた）。読むのも書くのもアプリ時間だけ（一覧の読み込み・並べ替え・描画）。
            fl.lst.pool = app_alloc_psram_high(pool, 4, "filer names");
            fl.order = app_alloc((ents * sizeof(uint16_t)), 4, "filer order");
            if (((fl.lst.ents && fl.lst.pool) && fl.order)) {
                fl.lst.max = ents;
                fl.lst.pool_size = pool;
                if (i) {
                    char m[96];
                    snprintf(
                        m, sizeof m,
                        "[filer] list: smaller buffers (entries %u, names %u B) because SRAM is fragmented",
                        ents, pool);
                    fio_log(m);
                }
                break;
            }
            if (fl.lst.ents)
                app_free(fl.lst.ents);
            if (fl.lst.pool)
                app_free_psram(fl.lst.pool);
            if (fl.order)
                app_free(fl.order);
            fl.lst.ents = NULL;
            fl.lst.pool = NULL;
            fl.order = NULL;
            // 【2026-11-18】大きさを落とす前に、1 回だけ SRAM をコンパクションして同じ段を試す
            if (compacted)
                break;
            compacted = true;
            // 求めるのは「1 つずつの最大」の連続空き（合計ではない。合計を求めると必ず abort する）
            size_t one = ((ents * sizeof(usbfat_dirent_t)));
            if ((pool > one))
                one = pool;
            if (((ents * sizeof(uint16_t)) > one))
                one = ((ents * sizeof(uint16_t)));
            (void)vmem_compact_request(one);
        }
        if (((fl.lst.ents && fl.lst.pool) && fl.order))
            break;
    }
    if ((((!fl.lst.ents) || (!fl.lst.pool)) || (!fl.order)))
        return false;
    // 持ち主はアプリのタスクにする。ファイラーが言語のために終わっても登録が残り、
    // 言語のタスクから画面モードを変えるときに一覧を動かせる（2026-11-03）。
    void *const owner = app_task_handle();
    (void)vmem_move_register_as(fl.lst.ents, list_buf_moved, (&fl.lst.ents),
                                owner);
    // names は PSRAM（SRAM のコンパクションでは動かない）
    (void)vmem_move_register_as(fl.order, list_buf_moved, (&fl.order), owner);
    have_bufs = true;
    return true;
}

static void request_list(void) {
    // 【2026-11-27】起動バナーの間は一覧を読まない（置き場 11KB を取らない）。バナーの間の SRAM が足りず、免責の後ろの行のグリフが
    // 取れなかった。want_list は立てたままなので、バナーが終わって filer_hold(false) のあとに読む
    if (held)
        return;
    if (py_active())
        return; // MicroPython 実行中は一覧を作り直さない（SRAM をローレゾ面へ。2026-10-30）
#if SGNANO_RUBY
    if (rb_active())
        return; // Ruby・SGX の実行中も（2026-10-31: ドライブがつながり直すたびに一覧の置き場 36KB を取り直し、
    // stress.sgx のモード 3 で FAT の受け場が取れなくなった）。戻ったら読み直す
#endif
    // ZMODEM の間は新しい一覧を読み始めない（USB ホストの取り合い。2026-10-29。
    // A: の ZMODEM 送信中に CD のディレクトリ読み出しが始まると、ZMODEM の応答が止まることがあった）
    if (((((((((((cur < 0) || fl.busy) || fsrc_busy()) || fcopy_active()) ||
              fio_wr_busy) ||
             fzm_active()) ||
            ftree_active()) ||
           frender_active()) ||
          farc_busy()) ||
         fvgm_active()))
        return; // 塞がっていれば次のフレームに（コピー・コピー先の木・WAV 書き出し・VGM 再生も）
    if ((fs_writing(fs_vol(0)) || fs_writing(fs_vol(1))))
        return; // exFAT・NTFS の書き込みの最中（一覧の置き場を返して作業場に回したとき。2026-10-31。
    // 2026-11-01: fs_busy だと、開いたままの読み出しの流れでも待ち続け、一覧が「0 entries」のまま止まった）
    const drive_t *d = (&drives[cur]);
    want_list = false;
    if ((!d->ready)) {
        list_valid = false;
        dirty = true;
        return;
    }
    if ((d->kind == DRV_CD)) {
        if ((!toc_n)) {
            list_valid = false;
            dirty = true;
            return;
        } // TOC を待つ（filer_app_time が読む）
        if ((!cd_is_data())) {
            list_valid = true;
            dirty = true;
            return;
        } // 音楽 CD: トラック一覧
    }
    const bool fsv =
        (((d->kind == DRV_MSC) &&
          ((d->pfs == PFS_EXFAT) ||
           (d->pfs == PFS_NTFS)))); // exFAT・NTFS（src/fs/、2026-10-09）
    printf("[filer] list: pfs=%u %s fsv=%d\n", (unsigned)d->pfs,
           usbpart_fs_name(d->pfs), (int)fsv);
    if ((!fsv)) { // FAT・S: へ来たら、前の exFAT・NTFS のボリュームを閉じる
        fsvol_t *old = fs_vol(
            0); // （開いたままだと SRAM 約 6KB を占め、移動先ツリーの別ボリュームが開けない。2026-11-09）
        if ((old && (!fs_busy(old)))) {
            fs_close(old);
            fsrc_use_fs(NULL);
        }
    }
    if (fsv) { // ボリュームを開いてから（枠 0。区画が変われば開き直す）
        const fsvol_t *v = fs_vol(0);
        if ((((!v) || (v->msc != d->idx)) || (v->part_lba != d->plba))) {
            v = fs_open(0, d->idx, d->plba,
                        ((d->pfs == PFS_EXFAT) ? FSV_EXFAT : FSV_NTFS));
            if ((!v)) {
                list_valid = false;
                dirty = true;
                set_msg("could not open the volume (no memory?)");
                return;
            }
        }
        if ((!fs_ready(v))) {
            if (fs_error(v)) {
                list_valid = false;
                dirty = true;
                char m[TEXT_COLS + 1];
                snprintf(m, sizeof m, "could not open the volume: %s",
                         fs_error(v));
                set_msg(m);
                fio_log("[filer] fs: could not open the volume");
                return;
            }
            want_list = true; // 開き終えたら読む（fs_poll が進める）
            set_msg("opening the volume...");
            return;
        }
    }
    if ((((d->kind == DRV_MSC) && (!fsv)) &&
         (!usbpart_is_fat(
             d->pfs)))) { // FAT・exFAT・NTFS 以外の区画（ext）はまだ読めない
        list_valid = false;
        dirty = true;
        char m[TEXT_COLS + 1];
        if ((d->pfs == PFS_UNKNOWN))
            snprintf(m, sizeof m, "no file system found on this partition");
        else
            snprintf(m, sizeof m,
                     "%s -- not supported yet (FAT / exFAT / NTFS only)",
                     usbpart_fs_name(d->pfs));
        set_msg(m);
        return;
    }
    // 一覧を読む間は下書き（約 14KB）を返す（2026-11-03）。USB の FAT は一覧の作業に 1〜32KB を SRAM から取るので、
    // 下書きと並ぶと足りず、A: の一覧が「could not start」になっていた。描くときに取り直す（取れなければ下書きなしで描く）
    filer_release_compose();
    if ((!alloc_bufs())) {
        set_msg("no memory for the file list");
        fio_log("[filer] list: no memory");
        return;
    }
    usbfat_quiet = true;
    fl.done = false;
    fl.sorted = false;
    fl.busy = true;
    list_valid = false;
    bool started;
    if (((d->kind == DRV_CD) || (d->kind == DRV_VCD))) {
        isofs_use_vimg(((d->kind == DRV_VCD) ? (int)d->idx : -1));
        started =
            isofs_list(path, (&fl.lst), fio_list_done); // データの CD: ISO9660
    } else if (fsv)
        started = fs_list(fs_vol(0), path, (&fl.lst), fio_list_done);
    else {
        if ((((d->kind == DRV_MSC) || (d->kind == DRV_SYS)) ||
             (d->kind == DRV_VFD))) {
            usbfat_use_msc(d->idx);
            usbfat_use_part_lba(d->plba);
        } else
            usbfat_use_floppy(true);
        started = usbfat_list(path, (&fl.lst), fio_list_done);
    }
    if ((!started)) {
        fl.busy = false;
        fio_log("[filer] list: could not start");
        if ((list_retries <
             LIST_RETRY_MAX)) { // マウントの直後は準備ができていないことがある
            list_retries++;
            list_retry_at =
                ((to_ms_since_boot(get_absolute_time()) + LIST_RETRY_MS));
            set_msg("reading the directory... (retrying)");
        } else {
            // USB のドライブが準備できていても FAT を読めないことがある（空・非対応の区画）。
            // そのときは S: へ退避して、一覧の無い画面で止まらないようにする（2026-11-03）
            int sys = -1;
            for (unsigned i = 0; (i < n_drives); (i++))
                if (((drives[i].kind == DRV_SYS) && drives[i].ready)) {
                    sys = (int)i;
                    break;
                }
            if ((((cur >= 0) && (drives[cur].kind != DRV_SYS)) && (sys >= 0))) {
                cur = sys;
                cur_drv = drives[sys];
                cur_auto = false;
                path[0] = 0;
                cursor = ((top = 0));
                list_retries = 0;
                want_list = true;
                cur_ready = drives[sys].ready;
                list_valid = false;
                dirty = true;
                set_msg("the drive could not be read; showing S:");
            } else
                set_msg("could not read the directory");
        }
    } else
        set_msg("reading the directory...");
}

static bool in_root(void) {
    return (!path[0]);
}
static unsigned view_count(void) {
    if ((cur < 0))
        return 0;
    if (cd_tracks())
        return toc_n;
    if ((!list_valid))
        return 0;
    return (((in_root() ? 0u : 1u) + fl.lst.n));
}

static unsigned list_dirs,
    list_files; // いまのフォルダの中身の数と大きさ（見出しの 3 行目）
static uint64_t list_bytes;
static uint32_t fl_size_of(unsigned e) {
    return ((((e < fl.lst.n) && (!(fl_ent(e)->attr & USBFAT_ATTR_DIR)))
                 ? fl_ent(e)->size
                 : 0u));
}

// 一覧を読み終えたら（並べ替えは fio.c が開始後に済ませている）
static void list_arrived(void) {
    fl.done = false;
    // 【2026-11-16】置き場を返したあと（release_bufs）に読み終えた一覧が残っていると、NULL の並び順の表を読み、ROM の中の値を番号にして
    // 項目の表の外を読んで HardFault になった（101 個の部品を受け取ったあとの読み直しと、4MB の結合の前の置き場の返却が重なった）
    if (((((!have_bufs) || (!fl.lst.ents)) || (!fl.lst.pool)) || (!fl.order))) {
        list_valid = false;
        want_list = true;
        return;
    }
    sel_anchor =
        -1; // 一覧が替わった: 範囲選びと印を解く（番号が別の項目を指すので）
    marks_clear();
    {
        char m[96];
        snprintf(m, sizeof m, "[filer] list: %s, %u entries",
                 (fl.ok ? "ok" : "FAILED"), fl.lst.n);
        fio_log(m);
    }
    if ((!fl.ok)) {
        list_valid = false;
        if (usbfat_timed_out) { // ドライブが答えなかった（HDD の電源が切れたなど）: 区画から調べ直す
            usbfat_timed_out = false;
            fio_log(
                "[filer] the drive did not answer -- reading the partitions again");
            rescan_partitions();
            set_msg("the drive did not answer -- reading the partitions again");
            return;
        }
        if ((list_retries <
             LIST_RETRY_MAX)) { // マウントの直後などで塞がっていた: 少し待って読み直す
            list_retries++;
            list_retry_at =
                ((to_ms_since_boot(get_absolute_time()) + LIST_RETRY_MS));
            set_msg("reading the directory... (retrying)");
        } else {
            set_msg("could not read the directory (not FAT12/16/32?)");
            if (((cur >= 0) && (drives[cur].kind == DRV_MSC)))
                rescan_partitions(); // 中身が入れ替わったのかもしれない
        }
        return;
    }
    list_retries = 0;
    list_valid = true;
    cursor = 0;
    if (select_after
            [0]) { // 上のフォルダへ戻ったら出てきたフォルダに、ビュアーから戻ったら開いたファイルに
        const unsigned n = view_count();
        cursor = (((select_idx < n) ? select_idx : (n ? (n - 1u) : 0u)));
        for (unsigned i = 0; (i < fl.lst.n); (i++))
            if ((!strcmp(fl_name(i), select_after))) {
                cursor = ((i + (in_root() ? 0u : 1u)));
                break;
            }
        select_after[0] = 0;
    }
    select_idx = 0;
    top = (((cursor / PAGE) * PAGE));
    if (fl.lst.truncated)
        set_msg("too many entries -- showing the first ones");
    else
        msg[0] = 0;
    list_dirs = ((list_files = 0));
    list_bytes = 0; // 見出しの 3 行目（2026-10-24）
    for (unsigned i = 0; (i < fl.lst.n); (i++)) {
        if ((fl_ent(i)->attr & USBFAT_ATTR_DIR))
            list_dirs++;
        else {
            list_files++;
            list_bytes += fl_ent(i)->size;
        }
    }
    dirty = true;
}

// ---- 描画 ----
static int head_minute = -1; // 見出しの 5 行目の時刻の分（変わったら描き直す）
static void bytes_str(
    uint64_t v, char *out,
    unsigned n) { // 見出しの大きさ: "1,234 KB" のように 1024 で（2026-10-24）
    if ((v < 10240u))
        snprintf(out, n, "%lu B", (unsigned long)v);
    else if ((v < ((10ull * 1024u) * 1024u)))
        snprintf(out, n, "%lu KB", (unsigned long)(v / 1024u));
    else if ((v < (((10ull * 1024u) * 1024u) * 1024u)))
        snprintf(out, n, "%lu MB", (unsigned long)(v / (1024u * 1024u)));
    else
        snprintf(out, n, "%lu GB",
                 (unsigned long)(v / ((1024ull * 1024u) * 1024u)));
}
static void size_str(uint32_t v, char *out, unsigned n) {
    if ((v < 100000u))
        snprintf(out, n, "%lu", (unsigned long)v);
    else if ((v < 10000000u))
        snprintf(out, n, "%lu.%luK", (unsigned long)(v / 1024u),
                 (unsigned long)(((v % 1024u) * 10u) / 1024u));
    else if ((v < 1000000000u))
        snprintf(out, n, "%lu.%luM", (unsigned long)(v >> 20),
                 (unsigned long)(((v & 0xFFFFFu) * 10u) >> 20));
    else
        snprintf(out, n, "%lu.%luG", (unsigned long)(v >> 30),
                 (unsigned long)(((v & 0x3FFFFFFFu) * 10u) >> 30));
}

static void draw_item(unsigned i, unsigned x, unsigned y) {
    const bool on = ((i == cursor));
    char nm[48], sz[16] = "";
    const char *name;
    bool dir = false;
    if (cd_tracks()) {
        const uint32_t secs = (((toc_start[(i + 1u)] - toc_start[i]) / 75u));
        const bool audio = (((toc_audio[(i / 8u)] >> (i % 8u)) & 1u));
        snprintf(nm, sizeof nm, "Track %02u  %s", (i + 1u),
                 (audio ? "audio" : "data"));
        snprintf(sz, sizeof sz, "%2lu:%02lu", (unsigned long)(secs / 60u),
                 (unsigned long)(secs % 60u));
        name = nm;
    } else if (((!in_root()) && (i == 0))) {
        name = "..";
        dir = true;
    } else {
        const unsigned k = ((i - (in_root() ? 0u : 1u)));
        name = fl_name(k);
        dir = (((fl_ent(k)->attr & USBFAT_ATTR_DIR) != 0));
        if (dir)
            snprintf(sz, sizeof sz, "<DIR>");
        else
            size_str(fl_ent(k)->size, sz, sizeof sz);
    }
    if (((dir && (name[0] == '.')) && (name[1] == '.')))
        snprintf(sz, sizeof sz, "<UP>");
    const bool sel = (((!on) && in_sel(i)));
    uint16_t a = ((on ? C_CURSOR : (sel ? C_SEL : (dir ? C_DIR : C_FILE))));
    if ((((((!on) && (!sel)) && (!cd_tracks())) && (in_root() || i)) &&
         (fl_ent((i - (in_root() ? 0u : 1u)))->attr &
          (USBFAT_ATTR_HIDDEN | USBFAT_ATTR_SYSTEM))))
        a = C_HIDDEN;                 // 隠し・システムは暗く（2026-10-16）
    const bool solid = ((on || sel)); // 背景を塗る行（カーソル・選んだ項目）
    for (unsigned k = 0; (k < (COL_W - 1u)); (k++))
        text_put((x + k), y, (solid ? ' ' : 0),
                 (solid ? a : TATTR_CLEAR)); // 前の中身を消す
    if ((dir || cd_tracks()))
        text_puts_clip((x + 1u), y, name, NAME_CELLS, a);
    else { // ファイル: 名前の欄の右端 3 桁に拡張子を色を変えて（長い名前でも見えるように）
        const char *dot = strrchr(name, '.');
        if ((dot == name))
            dot = NULL; // 先頭のピリオドは拡張子の区切りにしない
        char base[256];
        const size_t bl = ((dot ? (size_t)(dot - name) : strlen(name)));
        memcpy(base, name,
               ((bl < (sizeof base - 1u)) ? bl : (sizeof base - 1u)));
        base[((bl < (sizeof base - 1u)) ? bl : (sizeof base - 1u))] = 0;
        text_puts_clip((x + 1u), y, base, ((NAME_CELLS - EXT_CELLS) - 1u), a);
        if (dot)
            text_puts_clip((((x + 1u) + NAME_CELLS) - EXT_CELLS), y, (dot + 1),
                           EXT_CELLS,
                           (on ? C_EXT_CUR : (sel ? C_EXT_SEL : C_EXT)));
    }
    const unsigned w = (unsigned)strlen(sz);
    text_puts((((x + COL_W) - 2u) - w), y, sz, a);
    if ((((!cd_tracks()) && (in_root() || i)) &&
         is_marked(
             (i - (in_root() ? 0u
                             : 1u))))) // 印（Space）: 名前の左に明るい赤の「*」
        text_put(
            x, y, '*',
            (on ? TATTR(10, 13)
                : (sel ? TATTR(10, 15) : (TATTR(10, 0) | TATTR_BG_TRANS))));
}

// F1 のヘルプ（2026-10-17 に日本語・4 ページにした。Rev01.003。2026-11-19 に画面と USB・時計を分けて 6 ページ）。左右でページを替え、F1 か ESC で閉じる。
// k = キー（左の欄、ASCII）、d = 説明（右の欄）。k が NULL の行は見出し、"" は説明だけ（前の行の続き）。
// キーを変えたら、ここと scripts/make_keysheet.py の DESC の両方を直すこと
typedef struct {
    const char *k, *d;
} help_line_t;
static const help_line_t help_p1[] = {
    {NULL, "一覧（ファイルとフォルダを 2 列 x 19 行に並べる）"},
    {"Up Down Left Right", "カーソルを動かす（左右は隣の列へ）"},
    {"PgUp PgDn", "前のページ / 次のページ"},
    {"Home / Shift+Home", "全部に印 / 印を反転（PC-98 FD と同じ）"},
    {"Ctrl+Home / End", "先頭 / 最後"},
    {"Space / Tab", "印を付けて次へ / 印だけ付ける"},
    {"Shift+矢印", "範囲を選ぶ（Space でその範囲に印）"},
    {"Enter / F2 / X", "フォルダに入る・ファイルを開く（F2/X は実行）"},
    {"BS", "上のフォルダへ"},
    {"L / F9", "ドライブを選ぶ（USB・フロッピー・CD・S: 内蔵）"},
    {"C / F3", "コピー（Shift+C / Shift+F3 は行き先を木から）"},
    {"M / Shift+F3", "移動"},
    {"D / F4", "削除（Shift+D / Shift+F4 はフォルダ削除）"},
    {"R / F5", "名前を変える"},
    {"A / Shift+F1", "属性を変える"},
    {"E / Shift+F8", "エディタで開く"},
    {"V / Shift+F9", "テキスト表示（Shift+V / Ctrl+Alt+F7 は 16 進）"},
    {"I / Shift+F2", "ドライブの情報"},
    {"K / N", "フォルダを作る（Shift+F5） / 新しいファイル（Ctrl+F1）"},
    {"H / F6 / S-F6   J", "シェル sgsh / 媒体を取り出す"},
    {"Ctrl+R / Ctrl+Alt+F5", "読み直す"},
    {"ESC", "窓を閉じる・選択を解く（サブフォルダでは上位へ）"},
};
static const help_line_t help_p2[] = {
    {NULL, "ファイルの操作（FD と同じ。印・範囲・カーソルの順）"},
    {"C / F3", "コピー: 行き先は木から選ぶ。ESC で止める"},
    {"M / Shift+F3", "移動"},
    {"D / F4", "削除: y で確かめる。印・範囲をまとめて"},
    {"Shift+D / Shift+F4", "フォルダを削除（中身ごと）"},
    {"R / F5", "名前を変える（今の名前を直して Enter）"},
    {"A / Shift+F1", "属性: R 読み出し専用・H 隠し・S システム・A アーカイブ"},
    {"K / Shift+F5", "フォルダを作る"},
    {"N / Ctrl+F1", "新しいファイル（空）を作る"},
    {"E / Shift+F8", "エディタで開く"},
    {"V / Shift+F9", "テキストで表示（Shift+V / Ctrl+Alt+F7 は 16 進）"},
    {"H / F6 / Shift+F6", "シェル sgsh（exit / Ctrl-D でファイラーへ）"},
    {"I / Shift+F2", "選んでいるドライブの素性（INQUIRY・IDENTIFY）"},
    {"J", "FDD・LS-120・CD の媒体を取り出す"},
    {"Ctrl+R / Ctrl+Alt+F5", "一覧を読み直す（CD は TOC から）"},
    {"Alt+R / Alt+F9", "ZMODEM で PC から受け取る（zm.sh put）"},
    {"Alt+S / Alt+F10", "ZMODEM で PC へ送る（zm.sh get）"},
    {"Alt+M / Ctrl+F10", ".rb をコンパイルして .mrb を書き出す"},
    {"Alt+I / Ctrl+F5", "Ruby の REPL（1 行ずつ、Ctrl-D / ESC で終わり）"},
    {"Alt+P / Ctrl+Alt+F6", "MicroPython の REPL"},
    {"Ctrl+F11 / F12", "4MB ずつ分割 / .001 から結合"},
    {"Alt+F11 / F12", "分割 / 結合（Ctrl+F11 / F12 と同じ）"},
};
static const help_line_t help_p3[] = {
    {NULL, "画面（Alt+F。FD の F キーとぶつからない）"},
    {"Alt+F2 / F3", "FB（絵）/ テキスト面を出す・隠す"},
    {"Alt+F6", "FB の表示ページ（0〜3）"},
    {"F7 / F8", "FB を 0 で消す / 明るさを 1/2 に（RGB555）"},
    {"Ctrl+Alt+F2 / F3", "FB の表示ページを消す / 明るさを 1/2 に"},
    {"Alt+F1", "テキストの属性の見本"},
    {"Alt+F4", "モニタの EDID（起動時に読んだもの）"},
    {"Ctrl+Alt+F9", "フォント ROM のライセンスとクレジット"},
    {"Alt+PrintScreen", "見えている画面を PNG で保存（Alt+F5 も同じ）"},
};
static const help_line_t help_p4[] = {
    {NULL, "USB・時計・設定"},
    {"F10", "USB のエンドポイントと LAN（U: 10 秒に 1 度）"},
    {"F11", "時計（NTP で合わせた日本時間。s は 3 分に 1 度）"},
    {"Alt+F8", "設定（表示の言語・IME・キーボードロケール）"},
    {"Shift+F10", "S: ドライブのエラー検査（誤りがあれば直すか聞く）"},
    {"Shift+F12", "再起動（確かめの窓）。Ctrl+Alt+Del も同じ"},
    {"Ctrl+Alt+F10", "ADC のステレオ入力（GP40 / 41）を鳴らす"},
    {"Ctrl+Alt+F8", "VGM/VGZ を 96kHz/24bit WAV に書き出す"},
    {"F12", "表計算（SGCALC）を開く"},
    {"Shift+F11", "トラッカー（TRACKER）を開く"},
};
static const help_line_t help_p5[] = {
    {NULL, "テキスト・16 進のビュアー（less 風）"},
    {"j k Up Down Enter", "1 行"},
    {"Space b PgDn PgUp", "1 ページ"},
    {"d u", "半ページ"},
    {"g G Home End", "先頭 / 最後"},
    {"/ ?  n N", "探す（前へ・後ろへ）/ 次・前"},
    {"q ESC", "一覧へ戻る（F1 はビュアーのヘルプ）"},
    {NULL, ""},
    {NULL, "画像のビュアー"},
    {"any key", "一覧へ戻る（F2 F3 F6 F7 Shift+F2 F3 は効く）"},
    {NULL, ""},
    {NULL, "エディタ（E / Shift+F8）"},
    {"F2 / Ctrl-S", "保存する（UTF-8。改行と BOM は元のまま）"},
    {"F10 / ESC", "閉じる（変わっていれば Y / N / ESC）"},
    {"Ins", "挿入 / 上書き"},
    {"Ctrl+Space / F12", "IME（日本語・英語・ハングル）の入・切"},
    {"F9", "IME の言語（日本語 / English / 한국어）"},
    {"F6 / F7", "ひらがな / カタカナで確定"},
    {"F1", "エディタのヘルプ"},
    {NULL, ""},
    {NULL, "シェル"},
    {"H / F6 / Shift+F6", "シェル（csh の一部。exit / Ctrl-D で戻る、help で一覧）"},
};

static const help_line_t help_p6[] = {
    {"Release", SGNANO_RELEASE_NAME},
    {"Build", SGNANO_BUILD_ID},
    {"SGX ABI", SGNANO_ABI_TEXT},
    {"Font", "EmbFont16 v2.0 (Uni, 57404 glyphs)"},
    {"Languages", "62 (S:/SystemFiles/Locale/locales.7z)"},
    {NULL, ""},
    {NULL, "Licenses and known limitations are in the bundled docs."},
};

static const struct {
    const char *title;
    const help_line_t *l;
    unsigned n;
} help_pages[] = {
    {"一覧と移動", help_p1, ((sizeof help_p1 / sizeof help_p1[0]))},
    {"ファイルの操作", help_p2, ((sizeof help_p2 / sizeof help_p2[0]))},
    {"画面", help_p3, ((sizeof help_p3 / sizeof help_p3[0]))},
    {"USB・時計・設定", help_p4, ((sizeof help_p4 / sizeof help_p4[0]))},
    {"ビュアーとエディタ", help_p5, ((sizeof help_p5 / sizeof help_p5[0]))},
    {"About", help_p6, ((sizeof help_p6 / sizeof help_p6[0]))},
};
#define HELP_PAGES (sizeof help_pages / sizeof help_pages[0])
static unsigned help_page;

static void draw_help(void) {
    const unsigned w = TEXT_COLS, x = 0, y = HELP_TOP, h = HELP_ROWS,
                   kx = ((x + 3u)),
                   dx = ((x + 24u)); // 一覧の上に 80 桁いっぱい
    for (unsigned r = 0; (r < h); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), (y + r), ' ', C_BOX);
    char t[TEXT_COLS + 1];
    snprintf(t, sizeof t, L("ヘルプ  %u / %u  %s"), (help_page + 1u),
             (unsigned)HELP_PAGES, L(help_pages[help_page].title));
    text_puts_clip((x + 2u), y, t, (w - 4u), (C_BOX | TATTR_BOLD));
    const help_line_t *l = help_pages[help_page].l;
    for (unsigned i = 0;
         ((i < help_pages[help_page].n) && ((2u + i) < (h - 1u))); (i++)) {
        const unsigned r = (((y + 2u) + i));
        if ((!l[i].k)) {
            text_puts_clip((x + 2u), r, L(l[i].d), (w - 4u),
                           (C_BOX | TATTR_UNDER));
            continue;
        } // 見出し
        if (l[i].k[0])
            text_puts_clip(kx, r, L(l[i].k), ((dx - kx) - 1u), C_BOX);
        text_puts_clip(dx, r, L(l[i].d), (((x + w) - 1u) - dx), C_BOX);
    }
    text_puts_clip((x + 2u), ((y + h) - 1u),
                   L("Left Right: ページを替える    F1 / ESC: 閉じる"),
                   (w - 4u), C_BOX);
    filer_frame(x, y, w, h);
}

static int dst_kind(const drive_t *d);
// 見本の字を置く。字の間の空白は見本の属性（線・反転など）を付けず、ページの青地（C_BOX）だけにする
// （2026-10-28 ユーザー指示。属性のある空白はテキスト面が属性どおりに描くので、ここでは見本の属性を置かない）
static unsigned sample_puts(unsigned col, unsigned row, const char *s,
                            uint32_t attr) {
    const unsigned start = col;
    while ((*s)) {
        if (((*s) == ' ')) {
            col += text_put(col, row, ' ', C_BOX);
            s++;
            continue;
        } // 挟んだ空白は青地だけ（見本の属性は付けない）
        const unsigned char c = (unsigned char)(*s);
        unsigned n = 1;
        if (((c & 0xE0u) == 0xC0u))
            n = 2;
        else if (((c & 0xF0u) == 0xE0u))
            n = 3;
        else if (((c & 0xF8u) == 0xF0u))
            n = 4;
        char one[5];
        memcpy(one, s, n);
        one[n] = 0;
        col += text_puts(col, row, one, attr);
        s += n;
    }
    return ((col - start));
}
// テキスト面の属性の見本（Shift+F1、2026-10-10）。左右でページを替える（2026-10-27）。
// 1 = 属性と色（文字色 16 x 背景色 16、各ますに "Ab"）、2 = 左・右ラインの組み合わせ、3 = 倍角の複合例
#define ATTR_PAGES 3u
static void draw_attr_sample(void) {
    static const struct {
        const char *label;
        uint32_t attr;
    } items[] = {
        {"plain", 0},
        {"reverse", TATTR_REVERSE},
        {"blink (1 Hz)", TATTR_BLINK},
        {"underline", TATTR_UNDER},
        {"strike", TATTR_STRIKE},
        {"overline", TATTR_OVER},
        {"left line", TATTR_LEFT_LINE},
        {"right line", TATTR_RIGHT_LINE},
        {"bold", TATTR_BOLD},
        {"rotate 90", TATTR_ROT90},
        {"rotate 180", TATTR_ROT180},
        {"rotate 270", TATTR_ROT270},
        {"bold+under+over", (((TATTR_BOLD | TATTR_UNDER) | TATTR_OVER))},
        {"reverse+blink", ((TATTR_REVERSE | TATTR_BLINK))},
        {"rot 90 + bold", ((TATTR_ROT90 | TATTR_BOLD))},
    };
    // 左・右ライン（2026-10-27）: 単独と、ほかの線・反転・回転・ボールドとの組み合わせ
    static const struct {
        const char *label;
        uint32_t attr;
    } line_items[] = {
        {"left line", TATTR_LEFT_LINE},
        {"right line", TATTR_RIGHT_LINE},
        {"left + right", ((TATTR_LEFT_LINE | TATTR_RIGHT_LINE))},
        {"left + underline", ((TATTR_LEFT_LINE | TATTR_UNDER))},
        {"right + overline", ((TATTR_RIGHT_LINE | TATTR_OVER))},
        {"left + right + strike",
         (((TATTR_LEFT_LINE | TATTR_RIGHT_LINE) | TATTR_STRIKE))},
        {"left + right + reverse",
         (((TATTR_LEFT_LINE | TATTR_RIGHT_LINE) | TATTR_REVERSE))},
        {"all five lines",
         (((((TATTR_UNDER | TATTR_STRIKE) | TATTR_OVER) | TATTR_LEFT_LINE) |
           TATTR_RIGHT_LINE))},
        {"rot 90 + left + right",
         (((TATTR_ROT90 | TATTR_LEFT_LINE) | TATTR_RIGHT_LINE))},
        {"bold + left + right",
         (((TATTR_BOLD | TATTR_LEFT_LINE) | TATTR_RIGHT_LINE))},
    };
    // 倍角の複合例（2026-10-27）: 横倍角（DW）・縦倍角（DH）・両方に、線と反転を重ねる
    static const struct {
        const char *label;
        uint32_t attr;
    } dw_items[] = {
        {"double width", TATTR_DW},
        {"DW + underline", ((TATTR_DW | TATTR_UNDER))},
        {"DW + strike", ((TATTR_DW | TATTR_STRIKE))},
        {"DW + overline", ((TATTR_DW | TATTR_OVER))},
        {"DW + left + right",
         (((TATTR_DW | TATTR_LEFT_LINE) | TATTR_RIGHT_LINE))},
        {"DW + all five lines",
         ((((((TATTR_DW | TATTR_UNDER) | TATTR_STRIKE) | TATTR_OVER) |
            TATTR_LEFT_LINE) |
           TATTR_RIGHT_LINE))},
        {"DW + reverse", ((TATTR_DW | TATTR_REVERSE))},
    };
    static const char *const titles[ATTR_PAGES] = {
        "Text attributes and colors (Shift+F1)",
        "Text attributes: left / right lines (Shift+F1)",
        "Text attributes: double size (Shift+F1)",
    };
    static const char hex[] = "0123456789ABCDEF";
    // 字の間に 1 セル空ける（2026-10-28 ユーザー指示: 見やすく）。全角は 2 セルなので、その間にも 1 セル
    static const char sample_long[] = "A b Q あ い 漢", sample_short[] = "Y y";
    static const char sample_dw[] = "A b 漢", sample_wide[] = "A 漢";
    const unsigned n = ((sizeof items / sizeof items[0])), w = 78, x = 1, y = 3,
                   h = 21;
    const unsigned page = (((attr_page < ATTR_PAGES) ? attr_page : 0u));
    for (unsigned r = 0; (r < h); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), (y + r), ' ', C_BOX);
    text_puts_clip((x + 1), y, titles[page], (w - 2u), C_BOX);

    if ((page == 0)) {
        for (unsigned i = 0; (i < n); (i++)) { // 属性
            text_puts((x + 1), ((y + 2u) + i), items[i].label, C_BOX);
            sample_puts((x + 17), ((y + 2u) + i), sample_long,
                        (TATTR(15, 0) | items[i].attr));
            sample_puts((x + 32), ((y + 2u) + i), sample_short,
                        (TATTR(14, 4) | items[i].attr));
        }
        const unsigned cx = ((x + 38)); // 色の表: 上が背景色、左が文字色
        text_puts((cx - 3u), (y + 1), "fg\\bg", C_BOX);
        for (unsigned b = 0; (b < 16u); (b++))
            text_put(((cx + 3u) + (2u * b)), (y + 1), (uint32_t)hex[b], C_BOX);
        for (unsigned f = 0; (f < 16u); (f++)) {
            text_put((cx + 1u), ((y + 2u) + f), (uint32_t)hex[f], C_BOX);
            for (unsigned b = 0; (b < 16u); (b++)) {
                text_put(((cx + 3u) + (2u * b)), ((y + 2u) + f), 'A',
                         TATTR(f, b));
                text_put(((cx + 4u) + (2u * b)), ((y + 2u) + f), 'b',
                         TATTR(f, b));
            }
        }
        text_puts((x + 1), (y + 18),
                  "Left / Right: more examples (lines / double size)", C_BOX);
    } else if ((page == 1)) {
        const unsigned ln = ((sizeof line_items / sizeof line_items[0]));
        text_puts(
            (x + 1), (y + 1),
            "lines are 1-dot at the display cell edge; doubled text gets them per cell",
            C_BOX);
        for (unsigned i = 0; (i < ln); (i++)) {
            text_puts((x + 1), ((y + 3u) + i), line_items[i].label, C_BOX);
            sample_puts((x + 25), ((y + 3u) + i), sample_long,
                        (TATTR(15, 0) | line_items[i].attr));
            sample_puts((x + 41), ((y + 3u) + i), sample_short,
                        (TATTR(14, 4) | line_items[i].attr));
        }
    } else {
        const unsigned dn = ((sizeof dw_items / sizeof dw_items[0]));
        text_puts(
            (x + 1), (y + 1),
            "DW = double width, DH = double height.  Lines are 1 dot after doubling.",
            C_BOX);
        for (unsigned i = 0; (i < dn); (i++)) { // 横倍角
            text_puts((x + 1), ((y + 3u) + i), dw_items[i].label, C_BOX);
            sample_puts((x + 25), ((y + 3u) + i), sample_dw,
                        (TATTR(15, 0) | dw_items[i].attr));
            sample_puts((x + 40), ((y + 3u) + i), sample_short,
                        (TATTR(14, 4) | dw_items[i].attr));
        }
        text_puts((x + 1), (y + 11), "DH + left + right",
                  C_BOX); // 縦倍角（2 行を使う）
        sample_puts(
            (x + 25), (y + 11), sample_dw,
            (((TATTR(15, 0) | TATTR_DH) | TATTR_LEFT_LINE) | TATTR_RIGHT_LINE));
        sample_puts(
            (x + 40), (y + 11), sample_short,
            (((TATTR(14, 4) | TATTR_DH) | TATTR_LEFT_LINE) | TATTR_RIGHT_LINE));
        text_puts((x + 1), (y + 13), "DH + all five lines", C_BOX);
        sample_puts(
            (x + 25), (y + 13), sample_dw,
            ((((((TATTR(15, 0) | TATTR_DH) | TATTR_UNDER) | TATTR_STRIKE) |
               TATTR_OVER) |
              TATTR_LEFT_LINE) |
             TATTR_RIGHT_LINE));
        text_puts((x + 1), (y + 16), "DW+DH", C_BOX); // 両方（2 行を使う）
        sample_puts((x + 25), (y + 16), sample_wide,
                    ((TATTR(15, 0) | TATTR_DW) | TATTR_DH));
        text_puts((x + 1), (y + 18), "DW+DH + all five lines", C_BOX);
        sample_puts((x + 25), (y + 18), sample_wide,
                    (((((((TATTR(15, 0) | TATTR_DW) | TATTR_DH) | TATTR_UNDER) |
                        TATTR_STRIKE) |
                       TATTR_OVER) |
                      TATTR_LEFT_LINE) |
                     TATTR_RIGHT_LINE));
    }

    char f[64]; // 下の行: ページと閉じ方
    snprintf(f, sizeof f, "Left / Right: page  %u/%u        ESC: close",
             (page + 1u), ATTR_PAGES);
    text_puts((x + 1), ((y + h) - 1u), f, C_BOX);
    filer_frame(x, y, w, h);
}

// モニタの EDID（Shift+F4、2026-10-10）: 起動時に読んだもの（ddc_edid）を読み解いて、ブロック 0 のダンプも
static unsigned edid_y;
static void edid_emit(const char *line,
                      void *user) { // 1 行（長ければ折り返す）
    (void)user;
    const unsigned x = 3, w = ((TEXT_COLS - 6u));
    unsigned len = (unsigned)strlen(line), off = 0;
    while (((off < len) && (edid_y < 27u))) {
        char part[TEXT_COLS];
        const unsigned n = ((((len - off) < w) ? (len - off) : w));
        memcpy(part, (line + off), n);
        part[n] = 0;
        text_puts((x + (off ? 2u : 0u)), (edid_y++), part, C_BOX);
        off += n;
    }
}
static void draw_edid(void) {
    const unsigned x = 1, w = ((TEXT_COLS - 2u)), y = 1;
    for (unsigned r = y; (r < 28u); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), r, ' ', C_BOX);
    text_puts((x + 1), y,
              "Monitor (EDID, read at boot over DDC)   Shift+F4 / ESC: close",
              C_BOX);
    unsigned blocks;
    const char *why;
    const uint8_t *e = ddc_edid((&blocks), (&why));
    edid_y = ((y + 2u));
    if ((!e)) {
        char m[80];
        snprintf(m, sizeof m, "no EDID: %s", (why ? why : "?"));
        edid_emit(m, NULL);
        filer_frame(x, y, w, 27u);
        return;
    }
    edid_lines(e, blocks, edid_emit, NULL);
    edid_y++;
    for (unsigned l = 0; ((l < 8u) && (edid_y < 27u));
         (l++)) { // ブロック 0 のダンプ
        char m[80];
        int n = snprintf(m, sizeof m, "%03X:", (l * 16u));
        for (unsigned i = 0; (i < 16u); (i++))
            n += snprintf((m + n), (sizeof m - (unsigned)n), " %02X",
                          e[((l * 16u) + i)]);
        text_puts_clip((x + 2), (edid_y++), m, (w - 3u), C_BOX);
    }
    filer_frame(x, y, w, 27u);
}

// USB の割り込みエンドポイント（F8、2026-10-10）: EP1〜EP15 を縦に並べ、使っている機器を出す。開いている間は 0.5 秒ごとに描き直す
static void draw_usbep(void) {
    const unsigned x = 0, w = TEXT_COLS, y = 4;
    for (unsigned r = y; (r < (y + 20u)); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), r, ' ', C_BOX);
    text_puts(
        (x + 1), y,
        "USB endpoints (HCD pool) and devices   U: enum again  F10/ESC: close",
        C_BOX);
    text_puts(
        (x + 1), (y + 2),
        "EP   type dir     addr/ep    poll    VID:PID   device              on",
        C_BOX);
    for (unsigned i = 0; (i < 15u); (i++)) {
        char l[160];
        usbdiag_int_ep_line(i, l, sizeof l);
        text_puts_clip((x + 1), ((y + 3) + i), l, (w - 2u), C_BOX);
    }
    text_puts(
        (x + 1), (y + 18),
        "on: hub address-port.  LS = low speed via a hub.  Bulk endpoints count too.",
        C_BOX);
    char l[TEXT_COLS + 1];
    if (ecm_status(l, sizeof l))
        text_puts_clip((x + 1), (y + 19), l, (w - 2u),
                       C_BOX); // USB の LAN アダプタ（2026-10-10）
    else
        text_puts(
            (x + 1), (y + 19),
            "EP0 (control) and the fast reads / writes use the shared epx.",
            C_BOX);
    filer_frame(x, y, w, 20u);
}

// 再起動の確かめ（Shift+F12、2026-10-10）: 「再起動」「キャンセル」。選んでいるボタンは反転してブリンク（開いたときはキャンセル）
static void draw_reboot(void) {
    const unsigned w = 40, h = 7, x = (((TEXT_COLS - w) / 2u)), y = 10;
    for (unsigned r = 0; (r < h); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), (y + r), ' ', C_BOX);
    text_puts_clip((x + 2), (y + 1), L("sgnano を再起動しますか？"), (w - 4u),
                   C_BOX);
    text_puts((x + 2), (y + 2), "Reboot sgnano now?", C_BOX);
    const uint32_t on = (((C_BOX | TATTR_REVERSE) | TATTR_BLINK));
    text_puts((x + 6), (y + 4), L("[ 再起動 ]"),
              ((reboot_sel == 0) ? on : C_BOX));
    text_puts((x + 22), (y + 4), L("[ キャンセル ]"),
              ((reboot_sel == 1) ? on : C_BOX));
    text_puts((x + 2), (y + 6), "Left / Right  Enter  ESC", C_BOX);
    filer_frame(x, y, w, h);
}

// S: ドライブのエラー検査（Shift+F10、2026-11-13 ユーザー指示）: sysdisk_check の結果。誤りがあれば「修復する」「やめる」
static uint32_t fsck_errors(const sysdisk_check_t *r) {
    return (
        ((((r->size_fixed + r->freed) + r->cross) + r->bad) + r->fat2_fixed));
}
static void draw_fsck(void) {
    const unsigned w = 60, h = 15, x = (((TEXT_COLS - w) / 2u)), y = 7;
    for (unsigned r = 0; (r < h); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), (y + r), ' ', C_BOX);
    text_puts((x + 2), (y + 1), L("S: ドライブのエラー検査"),
              (C_BOX | TATTR_UNDER));
    char l[TEXT_COLS + 1];
    const sysdisk_check_t *r = (&fsck_res);
    snprintf(l, sizeof l, L("ファイル %lu  フォルダ %lu"),
             (unsigned long)r->files, (unsigned long)r->dirs);
    text_puts_clip((x + 3), (y + 3), l, (w - 5u), C_BOX);
    const char *const what[5] = {
        "大きさが鎖と合わない", "どこからも使われていないクラスタ",
        "重なったクラスタ", "壊れた項目", "FAT の 2 つの写しの食い違い"};
    const uint32_t n[5] = {r->size_fixed, r->freed, r->cross, r->bad,
                           r->fat2_fixed};
    for (unsigned i = 0; (i < 5u); (i++)) {
        snprintf(l, sizeof l, "%-*s %lu", 0, L(what[i]), (unsigned long)n[i]);
        text_puts_clip((x + 3), ((y + 4u) + i), l, (w - 5u),
                       (n[i] ? (C_BOX | TATTR_BOLD) : C_BOX));
    }
    const char *res = ((
        (fsck_stage == 0)
            ? L("エラーはありません。")
            : ((fsck_stage == 1)
                   ? L("エラーが見つかりました。修復しますか？")
                   : ((fsck_stage == 2)
                          ? L("修復しました（上は直した数）。")
                          : L("検査・修復できませんでした（S: が使用中）。")))));
    text_puts_clip((x + 2), (y + 10), res, (w - 4u), C_BOX);
    if ((fsck_stage == 1)) {
        const uint32_t on = (((C_BOX | TATTR_REVERSE) | TATTR_BLINK));
        text_puts((x + 10), (y + 12), L("[ 修復する ]"),
                  ((fsck_sel == 0) ? on : C_BOX));
        text_puts((x + 32), (y + 12), L("[ やめる ]"),
                  ((fsck_sel == 1) ? on : C_BOX));
    } else
        text_puts_clip((x + 2), (y + 12), L("何かキーで閉じる"), (w - 4u),
                       C_BOX);
    filer_frame(x, y, w, h);
}

// 設定の窓（Alt+F8、2026-10-25 ユーザー指示。2026-11-03 に IME とキーボードロケールを足した。2026-11-16 に Ctrl+Alt+F11 から Alt+F8 へ移した）
// 初めの面で「表示の言語」「IME」「キーボードロケール」を選び、Enter でそれぞれの一覧へ。
// 一覧で Enter すると決めて初めの面へ戻る。ESC は一覧では初めの面へ、初めの面では窓を閉じる。
// 3 つとも S:/SystemSettings/SystemSettings.cfg にまとめて settings.c が書く。
static void dlg_box(unsigned x, unsigned y, unsigned w, unsigned h,
                    const char *title);
static fstr_lang_t *set_langs; // PSRAM（open_settings で取る。2026-10-30）
static unsigned set_n;
static bool settings_lang_busy; // 表示の言語を切り替えている間（2026-11-17）
static char settings_lang_target[32]; // 切り替え先の名前（ダイアログに出す）
#define SET_ROWS 17u // 一覧に出す行の上限（窓を 27 行目より上に収める）
#define SET_TOP_ITEMS 6u // 初めの面の項目の数
#define SET_TOP_BOOT 5u  // 初めの面の「起動後の画面」

// 一覧の選択を、いまの設定に合わせる（窓を開いたとき・上の面から一覧へ入るとき）
static void settings_sync(void) {
    settings_sel = 0;
    for (unsigned i = 0; (i < set_n); (i++))
        if ((!strcmp(set_langs[i].code, fstr_lang())))
            settings_sel = i;
    settings_ime_sel = 0;
    ime_lang_info_t il[IME_LANG_COUNT] = {0};
    const unsigned in = ime_languages(il, IME_LANG_COUNT);
    for (unsigned i = 0; (i < in); (i++))
        if ((!strcmp(il[i].code, ime_language_code())))
            settings_ime_sel = i;
    settings_kbd_sel = 0;
    kbd_locale_t kl[KBD_LOCALES_MAX] = {0};
    const unsigned kn = kbd_locales(kl, KBD_LOCALES_MAX);
    for (unsigned i = 0; (i < kn); (i++))
        if ((!strcmp(kl[i].code, kbd_locale_code())))
            settings_kbd_sel = i;
    settings_wp_sel = 0;
    settings_dim_sel = (((settings_wallpaper_brightness() + 5u) / 10u));
    if ((settings_dim_sel > 10u))
        settings_dim_sel = 10u;
}

static void draw_settings_top(void) {
    // 幅は訳のいちばん長い行（項目名 34 桁・値 31 桁・案内 64 桁）に合わせた（2026-12-19。
    // 58 桁では英語でも "Wallpaper brightne" "ESC ca" と切れていた）
    const unsigned w = 76, h = 10, x = (((TEXT_COLS - w) / 2u)), y = 7;
    dlg_box(x, y, w, h, L("設定"));
    // 6 つ目は起動バナーのあとの画面（2026-12-18 ユーザー指示。Enter / Left / Right で切り替え）
    static const char *const NAME[SET_TOP_ITEMS] = {
        "表示の言語", "IME", "キーボードロケール", "壁紙", "壁紙の輝度",
        "起動後の画面"};
    const char *wp = settings_wallpaper();
    const char *wp_disp = L("(なし)");
    if ((wp && wp[0])) {
        const char *sl = strrchr(wp, '/');
        wp_disp = (((sl && sl[1]) ? (sl + 1) : wp));
    }
    char bri_s[80];
    snprintf(bri_s, sizeof bri_s, L("%u%% (100=原画 0=黒)"),
             settings_wallpaper_brightness());
    const char *value[SET_TOP_ITEMS] = {
        fstr_lang_name(), ime_language_name(), kbd_locale_name(), wp_disp,
        bri_s, (settings_boot_shell() ? L("シェル") : L("ファイラー"))};
    for (unsigned i = 0; (i < SET_TOP_ITEMS); (i++)) {
        const uint32_t a =
            (((i == settings_top_sel) ? (uint32_t)(C_BOX | TATTR_REVERSE)
                                      : C_BOX));
        for (unsigned k = 4u; (k < (w - 2u)); (k++))
            text_put((x + k), ((y + 2u) + i), ' ', a);
        text_put((x + 4u), ((y + 2u) + i),
                 ((i == settings_top_sel) ? '*' : ' '), a);
        text_puts_clip((x + 6u), ((y + 2u) + i), L(NAME[i]), 35u, a);
        text_puts_clip((x + 42u), ((y + 2u) + i), value[i], (w - 44u), a);
    }
    text_puts_clip((x + 2u), (y + 8u),
                   L("Up / Down  Enter 決める  Left/Right 輝度  ESC やめる"),
                   (w - 4u), C_DIM_BOX);
}

static void draw_settings_wp(void) {
    const unsigned w = 68, h = 9, x = (((TEXT_COLS - w) / 2u)), y = 8;
    dlg_box(x, y, w, h, L("壁紙"));
    const char *wp = settings_wallpaper();
    char cur_s[64];
    snprintf(cur_s, sizeof cur_s, "%s: %s", L("現在"),
             ((wp && wp[0]) ? wp : L("(なし)")));
    text_puts_clip((x + 2u), (y + 2u), cur_s, (w - 4u), C_DIM_BOX);
    static const char *const ITEMS[2] = {"壁紙を解除 (黒地)",
                                         "壁紙を再読み込み"};
    for (unsigned i = 0; (i < 2); (i++)) {
        const uint32_t a =
            (((i == settings_wp_sel) ? (uint32_t)(C_BOX | TATTR_REVERSE)
                                     : C_BOX));
        for (unsigned k = 4u; (k < (w - 2u)); (k++))
            text_put((x + k), ((y + 4u) + i), ' ', a);
        text_put((x + 4u), ((y + 4u) + i), ((i == settings_wp_sel) ? '*' : ' '),
                 a);
        text_puts_clip((x + 6u), ((y + 4u) + i), L(ITEMS[i]), (w - 8u), a);
    }
    text_puts_clip((x + 2u), (y + 7u),
                   L("PNG ファイルで Menu キーから「壁紙に設定」できます"),
                   (w - 4u), C_DIM_BOX);
}

static void draw_settings_dim(void) {
    const unsigned w = 74, h = 17, x = (((TEXT_COLS - w) / 2u)), y = 5;
    dlg_box(x, y, w, h, L("壁紙の輝度 (%)"));
    const unsigned cur_bri = settings_wallpaper_brightness();
    for (unsigned i = 0; (i <= 10u); (i++)) {
        const unsigned v = ((i * 10u));
        const bool now = ((cur_bri == v));
        const uint32_t a =
            (((i == settings_dim_sel) ? (uint32_t)(C_BOX | TATTR_REVERSE)
                                      : C_BOX));
        for (unsigned k = 4u; (k < (w - 2u)); (k++))
            text_put((x + k), ((y + 3u) + i), ' ', a);
        text_put((x + 4u), ((y + 3u) + i), (now ? '*' : ' '), a);
        char lbl[80];
        snprintf(
            lbl, sizeof lbl, "%3u%%%s", v,
            ((v == 0u) ? L(" (黒)")
                       : ((v == 50u)
                              ? L(" (既定)")
                              : ((v == 100u) ? L(" (原画そのまま)") : ""))));
        text_puts_clip((x + 6u), ((y + 3u) + i), lbl, (w - 8u), a);
    }
    text_puts_clip((x + 2u), ((y + h) - 2u),
                   L("Up / Down  Enter 決める  ESC 戻る"), (w - 4u), C_DIM_BOX);
}

static void draw_settings_list(void) {
    if ((settings_level == 4u)) {
        draw_settings_wp();
        return;
    }
    if ((settings_level == 5u)) {
        draw_settings_dim();
        return;
    }
    const unsigned level = settings_level;
    ime_lang_info_t il[IME_LANG_COUNT] = {0};
    kbd_locale_t kl[KBD_LOCALES_MAX] = {0};
    const unsigned n =
        (((level == 1) ? set_n
                       : ((level == 2) ? ime_languages(il, IME_LANG_COUNT)
                                       : kbd_locales(kl, KBD_LOCALES_MAX))));
    const unsigned sel =
        (((level == 1) ? settings_sel
                       : ((level == 2) ? settings_ime_sel : settings_kbd_sel)));
    const unsigned rows = (((n < SET_ROWS) ? n : SET_ROWS));
    unsigned first = 0;
    if ((sel >= rows))
        first = (((sel - rows) + 1u));
    const unsigned w = 74, h = ((7u + rows)), x = (((TEXT_COLS - w) / 2u));
    const unsigned y = ((((h + 8u) <= 27u) ? 8u : (27u - h)));
    dlg_box(x, y, w, h,
            ((level == 1) ? L("表示の言語 (Language)")
                          : ((level == 2) ? "IME" : L("キーボードロケール"))));
    for (unsigned r = 0; (r < rows); (r++)) {
        const unsigned i = ((first + r));
        const bool now =
            (((level == 1)
                  ? (!strcmp(set_langs[i].code, fstr_lang()))
                  : ((level == 2) ? (!strcmp(il[i].code, ime_language_code()))
                                  : (!strcmp(kl[i].code, kbd_locale_code())))));
        const uint32_t a =
            (((i == sel) ? (uint32_t)(C_BOX | TATTR_REVERSE) : C_BOX));
        const char *name =
            (((level == 1) ? set_langs[i].name
                           : ((level == 2) ? il[i].name : kl[i].name)));
        const char *code =
            (((level == 1) ? set_langs[i].code
                           : ((level == 2) ? il[i].code : kl[i].code)));
        for (unsigned k = 4u; (k < (w - 2u)); (k++))
            text_put((x + k), ((y + 3u) + r), ' ', a);
        text_put((x + 4u), ((y + 3u) + r), (now ? '*' : ' '), a);
        text_puts_clip((x + 6u), ((y + 3u) + r), name, 30u, a);
        text_puts_clip((x + 38u), ((y + 3u) + r), code, (w - 40u), a);
    }
    text_puts_clip((x + 2u), ((y + h) - 2u),
                   L("Up / Down  Enter 決める  ESC 戻る"), (w - 4u), C_DIM_BOX);
}

static void draw_settings_busy(void) {
    const unsigned w = 56, h = 6, x = (((TEXT_COLS - w) / 2u)), y = 9;
    dlg_box(x, y, w, h, L("表示の言語 (Language)"));
    text_puts_clip((x + 2u), (y + 2u), L("読んでいます..."), (w - 4u), C_BOX);
    if (settings_lang_target[0])
        text_puts_clip((x + 2u), (y + 3u), settings_lang_target, (w - 4u),
                       C_BOX);
}

static void draw_settings(void) {
    if (settings_lang_busy) {
        draw_settings_busy();
        return;
    }
    if ((settings_level == 0))
        draw_settings_top();
    else
        draw_settings_list();
}
static void open_settings(void) {
    fstr_rescan(); // S: に足された言語も出す（集め終えたら並びを替える）
    if ((!set_langs))
        set_langs = pmem_alloc((sizeof(fstr_lang_t) * FSTR_LANGS), 4,
                               VMEM_HEAP_HIGH, "set langs");
    set_n = ((set_langs ? fstr_langs(set_langs, FSTR_LANGS) : 0));
    settings_level = 0;
    settings_top_sel = 0;
    settings_sync();
    settings_menu = true;
    settings_dirty = false;
    show_help = false;
    drive_menu = false;
    dirty = true;
}
static void settings_key(int key) {
    if (settings_lang_busy)
        return; // 切り替え中はキーを受けない（2026-11-17）
    if ((settings_level == 0)) {
        if (((key == KEY_UP) && settings_top_sel)) {
            settings_top_sel--;
            settings_dirty = true;
            return;
        }
        if (((key == KEY_DOWN) && ((settings_top_sel + 1u) < SET_TOP_ITEMS))) {
            settings_top_sel++;
            settings_dirty = true;
            return;
        }
        if (((settings_top_sel == 4u) &&
             ((key == KEY_LEFT) || (key == KEY_RIGHT)))) {
            unsigned b = settings_wallpaper_brightness();
            if ((key == KEY_LEFT))
                b = (((b >= 5u) ? (b - 5u) : 0u));
            else
                b = ((((b + 5u) <= 100u) ? (b + 5u) : 100u));
            settings_set_wallpaper_brightness(b);
            settings_dirty = true;
            return;
        }
        if (((settings_top_sel == SET_TOP_BOOT) &&
             (((key == KEY_ENTER) || (key == KEY_LEFT)) ||
              (key == KEY_RIGHT)))) {
            // ファイラー / シェルの 2 つだけなので、一覧を開かずにその場で切り替える
            settings_set_boot_shell((!settings_boot_shell()));
            settings_dirty = true;
            return;
        }
        if ((key == KEY_ENTER)) {
            settings_level = ((settings_top_sel + 1u));
            settings_sync();
            dirty = true;
            return;
        }
        if ((key == KEY_ESC)) {
            settings_menu = false;
            dirty = true;
        }
        return;
    }
    if ((key == KEY_ESC)) {
        settings_level = 0;
        dirty = true;
        return;
    }
    if ((settings_level == 4u)) {
        if (((key == KEY_UP) && settings_wp_sel)) {
            settings_wp_sel--;
            settings_dirty = true;
            return;
        }
        if (((key == KEY_DOWN) && ((settings_wp_sel + 1u) < 2u))) {
            settings_wp_sel++;
            settings_dirty = true;
            return;
        }
        if ((key == KEY_ENTER)) {
            if ((settings_wp_sel == 0u)) {
                settings_set_wallpaper("");
                set_msg("wallpaper: cleared");
            } else {
                fwp_request();
                set_msg("wallpaper: reloading...");
            }
            settings_level = 0;
            settings_dirty = true;
            dirty = true;
        }
        return;
    }
    if ((settings_level == 5u)) {
        if (((key == KEY_UP) && settings_dim_sel)) {
            settings_dim_sel--;
            settings_dirty = true;
            return;
        }
        if (((key == KEY_DOWN) && (settings_dim_sel < 10u))) {
            settings_dim_sel++;
            settings_dirty = true;
            return;
        }
        if ((key == KEY_ENTER)) {
            settings_set_wallpaper_brightness((settings_dim_sel * 10u));
            char m[48];
            snprintf(m, sizeof m, "wallpaper brightness: %u%%",
                     (settings_dim_sel * 10u));
            set_msg(m);
            settings_level = 0;
            settings_dirty = true;
            dirty = true;
        }
        return;
    }
    ime_lang_info_t il[IME_LANG_COUNT] = {0};
    kbd_locale_t kl[KBD_LOCALES_MAX] = {0};
    const unsigned n =
        (((settings_level == 1)
              ? set_n
              : ((settings_level == 2) ? ime_languages(il, IME_LANG_COUNT)
                                       : kbd_locales(kl, KBD_LOCALES_MAX))));
    unsigned *sel = (((settings_level == 1)
                          ? (&settings_sel)
                          : ((settings_level == 2) ? (&settings_ime_sel)
                                                   : (&settings_kbd_sel))));
    if ((key == KEY_UP)) {
        if ((*sel))
            (*sel)--;
        settings_dirty = true;
        return;
    }
    if ((key == KEY_DOWN)) {
        if ((((*sel) + 1u) < n))
            (*sel)++;
        settings_dirty = true;
        return;
    }
    if (((key != KEY_ENTER) || (!n)))
        return;
    if ((settings_level == 1)) {
        if ((((*sel) < set_n) &&
             (strcmp(set_langs[(*sel)].code, fstr_lang()) != 0))) {
            settings_set_lang(set_langs[(*sel)].code);
            fstr_request(set_langs[(*sel)].code);
            snprintf(settings_lang_target, sizeof settings_lang_target, "%s",
                     set_langs[(*sel)].name);
            settings_lang_busy = true; // 切り替え中の窓（2026-11-17）
            char l[64];
            snprintf(l, sizeof l, "[filer] language -> %s",
                     set_langs[(*sel)].code);
            fio_log(l);
        }
    } else if ((settings_level == 2)) {
        if ((((*sel) < IME_LANG_COUNT) &&
             (strcmp(il[(*sel)].code, ime_language_code()) != 0))) {
            settings_set_ime(il[(*sel)].code);
            ime_set_language(il[(*sel)].code);
            char l[64];
            snprintf(l, sizeof l, "[filer] IME language -> %s",
                     il[(*sel)].code);
            fio_log(l);
        }
    } else {
        if ((((*sel) < KBD_LOCALES_MAX) &&
             (strcmp(kl[(*sel)].code, kbd_locale_code()) != 0))) {
            settings_set_kbd(kl[(*sel)].code);
            kbd_set_locale(kl[(*sel)].code);
            char l[64];
            snprintf(l, sizeof l, "[filer] keyboard locale -> %s",
                     kl[(*sel)].code);
            fio_log(l);
        }
    }
    settings_level = 0;
    settings_dirty = true;
    dirty = true;
}

// ホットリブート: CD を止め（読み出しの途中でリセットすると光学ドライブが固まる）、音を消し、ログを出し切ってからウォッチドッグで
static void do_reboot(void) {
    if ((view == VIEW_CDPLAY)) {
        usbufi_play_stop();
        view = VIEW_NONE;
    }
    for (unsigned i = 0; (i < 300u); (i++)) {
        usbkbd_task();
        sleep_ms(1);
    } // 止めたあとの読み出しを終わらせる（上限 0.3 秒）
    audio_mute_all(true);
    filer_log_flush();
    printf("[filer] rebooting (hot reboot by the watchdog)\n");
    sleep_ms(20); // UART に出し切る
    watchdog_reboot(0, 0, 0);
    for (;;)
        tight_loop_contents();
}

static void reboot_key(int key) {
    if ((((key == KEY_LEFT) || (key == KEY_RIGHT)) || (key == KEY_TAB))) {
        reboot_sel ^= 1;
        dirty = true;
        return;
    }
    if (((key == KEY_ESC) || ((key == KEY_ENTER) && (reboot_sel == 1)))) {
        reboot_menu = false;
        dirty = true;
        return;
    } // やめたら知らせは出さずに戻る（2026-10-24）
    if (((key == KEY_ENTER) && (reboot_sel == 0)))
        do_reboot();
}

static void fsck_key(int key) {
    if ((fsck_stage == 1)) {
        if ((((key == KEY_LEFT) || (key == KEY_RIGHT)) || (key == KEY_TAB))) {
            fsck_sel ^= 1;
            dirty = true;
            return;
        }
        const bool yes = ((((key == 'y') || (key == 'Y')) ||
                           ((key == KEY_ENTER) && (fsck_sel == 0))));
        const bool no =
            (((((key == 'n') || (key == 'N')) || (key == KEY_ESC)) ||
              ((key == KEY_ENTER) && (fsck_sel == 1))));
        if (no) {
            fsck_menu = false;
            dirty = true;
            return;
        }
        if ((!yes))
            return;
        sysdisk_check_t r;
        if (sysdisk_check(
                true,
                (&r))) { // 直す（フラッシュに書く。アプリ時間に。FB は sysdisk が隠す）
            fsck_res = r;
            fsck_stage = 2;
            char m[160];
            snprintf(
                m, sizeof m,
                "[filer] S: repaired: size %lu freed %lu cross %lu bad %lu fat2 %lu",
                (unsigned long)r.size_fixed, (unsigned long)r.freed,
                (unsigned long)r.cross, (unsigned long)r.bad,
                (unsigned long)r.fat2_fixed);
            fio_log(m);
            want_list = true; // 一覧を読み直す（大きさが変わったかもしれない）
        } else
            fsck_stage = 3;
        dirty = true;
        return;
    }
    fsck_menu = false;
    dirty = true; // 結果を見たら何かキーで閉じる
}
static void
open_sysfsck(void) { // Shift+F10: S: のエラー検査（2026-11-13 ユーザー指示）
    if ((fio_wr_busy || usbfat_busy())) {
        set_msg("S: check: wait -- a file is being read or written");
        return;
    }
    sysdisk_check_t r;
    if ((!sysdisk_check(false, (&r)))) {
        set_msg("S: check: the drive is busy or not ready");
        return;
    }
    fsck_res = r;
    fsck_stage = ((fsck_errors((&r)) ? 1 : 0));
    fsck_sel = 1;
    char m[160];
    snprintf(
        m, sizeof m,
        "[filer] S: check: files %lu dirs %lu size %lu freed %lu cross %lu bad %lu fat2 %lu",
        (unsigned long)r.files, (unsigned long)r.dirs,
        (unsigned long)r.size_fixed, (unsigned long)r.freed,
        (unsigned long)r.cross, (unsigned long)r.bad,
        (unsigned long)r.fat2_fixed);
    fio_log(m);
    fsck_menu = true;
    show_help = false;
    drive_menu = false;
    dirty = true;
}

bool filer_owns_f10(void) {
    return (((view == VIEW_EDIT) || (view == VIEW_RUBY)));
} // エディタが開いている間は F10 をエディタへ（テスト用アプリへ移らない）

void filer_hold(bool on) {
    held = on;
    if ((!on))
        dirty = true;
}

#define C_DRVBOX                                                               \
    TATTR(15,                                                                  \
          4) // ドライブの一覧の窓: 濃い緑の地に白（2026-11-15 ユーザー指示）
static bool drv_fix_ask; // F3: 固定する文字を待っている（2026-11-16）
static void draw_drive_menu(void) {
    const unsigned x = 4, y = 4, w = 72;
    for (unsigned k = 0; (k < w); (k++))
        text_put((x + k), y, ' ', C_DRVBOX);
    if ((drv_fix_ask && (menu_cur < n_drives))) {
        char t[80];
        snprintf(
            t, sizeof t,
            L("%c: をどの文字に固定しますか（A〜Z、S を除く。ESC でやめる）"),
            drive_letter(menu_cur));
        text_puts_clip((x + 1), y, t, (w - 2u), (C_DRVBOX | TATTR_BLINK));
    } else
        text_puts_clip(
            (x + 1), y,
            L("ドライブ  文字 / Enter 選ぶ  F2 文字を固定・解除  F3 文字を決めて固定  L / ESC やめる"),
            (w - 2u), C_DRVBOX);
    if ((!n_drives)) {
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), (y + 1), ' ', C_DRVBOX);
        text_puts((x + 1), (y + 1), "(no drive)", C_DRVBOX);
        filer_frame(x, y, w, 2u);
        return;
    }
    unsigned rows = 0;
    const unsigned max_rows = 22u; // 5〜26 行目（27 行目はファンクションキー）
    for (unsigned i = 0; ((i < n_drives) && (rows < max_rows));
         (i++), (rows++)) {
        char line[96], d[72];
        drive_desc((&drives[i]), d, sizeof d);
        snprintf(line, sizeof line, "%c:%s%s", drive_letter(i),
                 (drives[i].fixed ? "*" : " "), d);
        uint16_t a = (((i == menu_cur) ? C_CURSOR : C_DRVBOX));
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), ((y + 1) + rows), ' ', a);
        text_puts_clip((x + 1), ((y + 1) + rows), line, (w - 2), a);
    }
    // 固定してあるが、つながっていない文字（空けてある）
    for (unsigned j = 0; ((j < FDRVFIX_ROWS) && (rows < max_rows)); (j++)) {
        const fdrvfix_t *f = fdrvfix_at(j);
        if ((((!f) || (!f->letter)) || (!f->on)))
            continue;
        bool here = false;
        for (unsigned i = 0; (i < n_drives); (i++))
            if ((drives[i].letter == f->letter)) {
                here = true;
                break;
            }
        if (here)
            continue;
        char line[96], part[12];
        if ((f->part == FDRVFIX_PART_ANY))
            part[0] = 0;
        else
            snprintf(part, sizeof part, L("  区画 %u"),
                     ((unsigned)f->part + 1u));
        snprintf(line, sizeof line,
                 L("%c:* （固定・つながっていません）%04X:%04X%s  %s"),
                 f->letter, f->vid, f->pid, part, f->serial);
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), ((y + 1) + rows), ' ', C_DRVBOX);
        text_puts_clip((x + 1), ((y + 1) + rows), line, (w - 2), TATTR(7, 4));
        rows++;
    }
    filer_frame(x, y, w, (1u + rows));
}

// ログに今の状態を1行（画面を見られないときのため）。変わったときだけ
static void log_state(void) {
    static unsigned last_cursor = (~0u), last_n = (~0u);
    static int last_cur = -2;
    const unsigned n = view_count();
    if ((((cursor == last_cursor) && (n == last_n)) && (cur == last_cur)))
        return;
    last_cursor = cursor;
    last_n = n;
    last_cur = cur;
    const char *name = "";
    if (((((cur >= 0) && n) && (!cd_tracks())) && list_valid)) {
        if (((!in_root()) && (cursor == 0)))
            name = "..";
        else
            name = fl_name((cursor - (in_root() ? 0u : 1u)));
    }
    char line[320];
    snprintf(line, sizeof line, "[filer] %c:/%s  %u entries  cursor %u %s",
             ((cur >= 0) ? drive_letter((unsigned)cur) : '-'), path, n, cursor,
             name);
    fio_log(line);
}

// ---- 属性と日時（2026-10-16）----
// 日時（UTC の秒）を日本時間の "2026-10-16 10:02" に。分からなければ "----------------"
static void time_str(uint32_t utc, char *out, unsigned n) {
    if ((!utc)) {
        snprintf(out, n, "----------------");
        return;
    }
    rtc_tm_t t;
    rtc_split(((uint64_t)utc * 1000000u), (&t));
    snprintf(out, n, "%04d-%02d-%02d %02d:%02d", t.year, t.mon, t.day, t.hour,
             t.min);
}
static void attr_str(uint8_t a, char out[5]) { // "RHSA"（無い印は '-'）
    out[0] = (((a & USBFAT_ATTR_RO) ? 'R' : '-'));
    out[1] = (((a & USBFAT_ATTR_HIDDEN) ? 'H' : '-'));
    out[2] = (((a & USBFAT_ATTR_SYSTEM) ? 'S' : '-'));
    out[3] = (((a & USBFAT_ATTR_ARCHIVE) ? 'A' : '-'));
    out[4] = 0;
}
static int cursor_file(void);
// 29 行目の左（B3）: ZMODEM の進みだけ（2026-10-24。ほかの知らせは窓、カーソルの項目の属性と日時は見出しの 4 行目へ移した）。右の版の表示は残す
static bool msg_on_b3(void) {
#if SGNANO_RUBY
    return fzm_active();
#else
    return false;
#endif
}
static char b3_note
    [112]; // 29 行目の覚え書き（外部実行ファイルの実行の時間など。次のキーで消える。2026-10-25）
static void draw_line28(void) {
    for (unsigned k = 0; (k < B3_LEFT); (k++))
        text_put(k, ROW_B3, ' ', C_BAR);
    if ((msg[0] && msg_on_b3()))
        text_puts_clip(1, ROW_B3, msg, (B3_LEFT - 2u), C_MSG);
    else if (b3_note[0])
        text_puts_clip(1, ROW_B3, b3_note, (B3_LEFT - 2u), C_ATTRLINE);
}

// 知らせの窓（2026-10-24 ユーザー指示: 一番下の行から窓へ）。一覧の下のほうに重ねる。MSG_SHOW_MS か何かキーで消える
#define MSG_BOX_W 76u
#define MSG_BOX_Y (LIST_TOP + LIST_ROWS - 5u)
static void draw_msg_box(void) {
    msg_box = ((msg[0] && (!msg_on_b3())));
    if ((!msg_box))
        return;
    const unsigned x = (((TEXT_COLS - MSG_BOX_W) / 2u)), y = MSG_BOX_Y;
    for (unsigned r = 0; (r < 4u); (r++))
        for (unsigned k = 0; (k < MSG_BOX_W); (k++))
            text_put((x + k), (y + r), ' ', C_BOX);
    text_puts((x + 2u), y, L("お知らせ"), ((C_BOX | TATTR_BOLD) | TATTR_UNDER));
    char ja[FJA_MAX];
    // 知らせは英語で作り（ログにも出す）、窓ではいまの言語に（2026-10-24 ユーザー指示、2026-10-25 から言語を選べる）。日本語で作った知らせは L() で
    if ((L(msg) != msg))
        snprintf(ja, sizeof ja, "%s", L(msg));
    else
        fstr_msg(msg, ja, sizeof ja);
    text_puts_clip((x + 2u), (y + 1u), ja, (MSG_BOX_W - 4u), C_MSG_BOX);
    // 訳が長くても右の枠（x + MSG_BOX_W - 1）に届かないよう切る（2026-12-05）
    text_puts_clip(((x + MSG_BOX_W) - 20u), (y + 3u), L("何かキーで閉じる"), 18u,
                   C_DIM_BOX);
    filer_frame(x, y, MSG_BOX_W, 4u);
}

// 外枠を線のアトリビュートで付ける（2026-10-29 ユーザー指示）。枠線の字は置かず、外周のセルの字と色はそのままに、
// 上端に OVER、下端に UNDER、左端に LEFT_LINE、右端に RIGHT_LINE を足す。角は両方が重なる。
static void frame_add(unsigned x, unsigned y, uint32_t bits) {
    uint16_t code;
    uint32_t a;
    if (text_get_raw(x, y, (&code), (&a)))
        text_put_raw(x, y, code, (a | bits));
}
void filer_frame(unsigned x, unsigned y, unsigned w, unsigned h) {
    if (((!w) || (!h)))
        return;
    for (unsigned k = 0; (k < w); (k++)) {
        frame_add((x + k), y, TATTR_OVER);
        frame_add((x + k), ((y + h) - 1u), TATTR_UNDER);
    }
    for (unsigned r = 0; (r < h); (r++)) {
        frame_add(x, (y + r), TATTR_LEFT_LINE);
        frame_add(((x + w) - 1u), (y + r), TATTR_RIGHT_LINE);
    }
}

// ---- 窓の枠（2026-10-24）: 紺地の箱・題・ボタン。確かめ（消す）と名前の入力で使う ----
static void dlg_box(unsigned x, unsigned y, unsigned w, unsigned h,
                    const char *title) {
    for (unsigned r = 0; (r < h); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), (y + r), ' ', C_BOX);
    for (unsigned k = 0; (k < w); (k++))
        text_put((x + k), y, ' ', C_DLG_TITLE);
    text_puts_clip((x + 2u), y, title, (w - 4u), C_DLG_TITLE);
    filer_frame(x, y, w, h);
}
static void dlg_buttons(unsigned x, unsigned y, unsigned w, const char *a,
                        const char *b, unsigned sel) {
    const uint32_t on = (((C_BOX | TATTR_REVERSE) | TATTR_BLINK));
    text_puts(((x + (w / 2u)) - 18u), y, a, ((sel == 0) ? on : C_BOX));
    text_puts(((x + (w / 2u)) + 4u), y, b, ((sel == 1) ? on : C_BOX));
}

// 見出しの 2〜5 行目（2026-10-24）
static void draw_head_rows(void) {
    for (unsigned r = 2; (r < HEAD_ROWS); (r++))
        for (unsigned k = 0; (k < TEXT_COLS); (k++))
            text_put(k, r, ' ', C_TITLE);
    char l[TEXT_COLS * 3];
    // 2: ドライブ
    if ((cur >= 0)) {
        char d[64];
        drive_desc((&drives[cur]), d, sizeof d);
        snprintf(l, sizeof l, L("ドライブ %c:  %s"),
                 drive_letter((unsigned)cur), d);
    } else
        snprintf(l, sizeof l, L("ドライブ  (なし)"));
    text_puts_clip(1, 2, l, (TEXT_COLS - 2u), C_TITLE);
    // 3: 中身の数と大きさ・印
    unsigned w3 = 0;
    if ((((cur >= 0) && list_valid) && cd_tracks()))
        snprintf(l, sizeof l, L("音楽 CD  %u トラック"), toc_n);
    else if (((cur >= 0) && list_valid)) {
        char a[24];
        bytes_str(list_bytes, a, sizeof a);
        snprintf(l, sizeof l, L("フォルダ %u  ファイル %u  合計 %s"), list_dirs,
                 list_files, a);
    } else
        snprintf(l, sizeof l, "%s", ((cur >= 0) ? L("読んでいます...") : ""));
    w3 = text_puts_clip(1, 3, l, (TEXT_COLS - 2u), C_TITLE);
    if ((((n_marks && list_valid) && (!cd_tracks())) &&
         (((1u + w3) + 6u) < TEXT_COLS))) { // 印（Space）の数と大きさは赤で
        char b[24];
        bytes_str(mark_bytes, b, sizeof b);
        snprintf(l, sizeof l, L("* 印 %u 個  %s"), n_marks, b);
        text_puts_clip(((1u + w3) + 5u), 3, l, (((TEXT_COLS - 2u) - w3) - 5u),
                       C_HEAD_MARK);
    }
    // 4: カーソルの項目の属性・更新日時・作成日時・大きさ（バイト）
    const int k = (((list_valid && (!cd_tracks())) ? cursor_file() : -1));
    if ((k >= 0)) {
        const usbfat_dirent_t *e = fl_ent((unsigned)k);
        char at[5], m[20], c[20], sz[24];
        attr_str(e->attr, at);
        time_str(e->mtime, m, sizeof m);
        time_str(e->ctime, c, sizeof c);
        if ((e->attr & USBFAT_ATTR_DIR))
            snprintf(sz, sizeof sz, "<DIR>");
        else
            snprintf(sz, sizeof sz, L("%lu バイト"), (unsigned long)e->size);
        snprintf(l, sizeof l, L("属性 %s   更新日時 %s   作成日時 %s   %s"), at,
                 m, c, sz);
        text_puts_clip(1, 4, l, (TEXT_COLS - 2u), C_HEAD_DIM);
    }
    // 5: 日時と FB のページ
    rtc_tm_t t;
    uint32_t us;
    static const char *const wd[7] = {"日", "月", "火", "水", "木", "金", "土"};
    if (rtc_local((&t), (&us)))
        snprintf(l, sizeof l, "%04d-%02d-%02d (%s) %02d:%02d", t.year, t.mon,
                 t.day, L(wd[(t.wday % 7)]), t.hour, t.min);
    else
        snprintf(l, sizeof l, L("時計は合わせていません（LAN の NTP）"));
    text_puts_clip(1, 5, l, 44u, C_HEAD_DIM);
    snprintf(l, sizeof l, L("FB  表示 %u  書込 %u"), app_fb_disp(),
             app_fb_write());
    text_puts(((TEXT_COLS - 1u) - (unsigned)strlen(l)), 5, l, C_HEAD_DIM);
    head_minute = ((rtc_local((&t), (&us)) ? t.min : -1));
}

// ---- 見出し（0・1 行目）とファンクションキー（27・28 行目）、版（29 行目の右）。2026-10-17。描き方は fchrome.c（ビュアーと共通）----
static void draw_header(void) {
    const int k = cursor_file();
    char cnt[40];
    snprintf(cnt, sizeof cnt, "%u %s ", view_count(),
             (cd_tracks() ? "tracks" : "entries"));
    chrome_header(((cur >= 0) ? drive_letter((unsigned)cur) : 0), path,
                  ((k >= 0) ? fl_name((unsigned)k) : NULL),
                  cnt); // カーソルの項目の名前（フォルダも）
    draw_head_rows();
}

// ファンクションキーの名前（8 桁の中に「番号 名前」）。空は割り当てなし
// 修飾キーの組み合わせごと（[0] ふつう・[1] Shift・[2] Ctrl・[3] Shift+Ctrl・[4] Alt …。fchrome.h の chrome_fkeys。2026-10-18 に 8 通りへ）
static const char *const fkey_label[CH_MODS][12] = {
    // 2026-11-12: PC-98 のファイラー FD の並び
    // ふつう: FD の F1〜F10。F11/F12 は時計・表計算
    {"1 ヘルプ", "2 実行", "3 ｺﾋﾟｰ", "4 削除", "5 名前", "6 シェル", "7 FB消去",
     "8 FB減光", "9 ﾄﾞﾗｲﾌﾞ", "10 EP表", "11 時計", "12 表計"},
    // Shift: FD の Shift+F1〜F10。F11/F12 はトラッカー・再起動
    {"1 属性", "2Drv情報", "3 移動", "4 削除", "5 ﾌｫﾙﾀﾞ", "6 シェル", "7",
     "8 編集", "9 表示", "10S:検査", "11 ﾄﾗｯｸ", "12再起動"},
    // Ctrl: ファイル操作の近道（従来のまま）
    {"1 新規", "2 ﾌｫﾙﾀﾞ", "3 名前", "4 属性", "5 REPL", "6 ｺﾋﾟｰ", "7 移動",
     "8 削除", "9 編集", "10ｺﾝﾊﾟｲﾙ", "11 分割", "12 結合"},
    {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11",
     "12"}, // Shift+Ctrl
    // Alt: 画面・道具。FD の F キーとぶつからない
    {"1 属性例", "2 FB切替", "3 文字面", "4 EDID", "5 画面写", "6 表示頁", "7",
     "8 設定", "9 ZM受信", "10ZM送信", "11 分割", "12 結合"},
    {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11",
     "12"}, // Shift+Alt
    // Ctrl+Alt: 空きキーへ移した機能
    {"1", "2 FB消去", "3 FB減光", "4", "5 再読込", "6 Python", "7 16進",
     "8 WAV", "9 ﾗｲｾﾝｽ", "10 ADC", "11", "12"},
    {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11",
     "12"}, // Shift+Ctrl+Alt
};
static unsigned fkey_mods; // いま表示している修飾キーの組み合わせ
static void draw_fkeys(void) {
    chrome_fkeys(fkey_label, fkey_mods);
}
static void draw_rev(void) {
    chrome_rev();
}

// 属性を変える窓（A）: 上下で選び Space か R / H / S / A で切り替え、Enter で書く、ESC でやめる
static const struct {
    uint8_t bit;
    char key;
    const char *label;
} attr_rows[4] = {
    {USBFAT_ATTR_RO, 'R', "Read-only  (no write / delete / rename)"},
    {USBFAT_ATTR_HIDDEN, 'H', "Hidden"},
    {USBFAT_ATTR_SYSTEM, 'S', "System"},
    {USBFAT_ATTR_ARCHIVE, 'A', "Archive"},
};
static void draw_attr_menu(void) {
    const unsigned w = 52, h = 10, x = (((TEXT_COLS - w) / 2u)), y = 9;
    for (unsigned r = 0; (r < h); (r++))
        for (unsigned k = 0; (k < w); (k++))
            text_put((x + k), (y + r), ' ', C_BOX);
    char t[TEXT_COLS + 1];
    snprintf(t, sizeof t, "Attributes of %.60s", name_buf);
    text_puts_clip((x + 2), (y + 1), t, (w - 4u), C_BOX);
    for (unsigned i = 0; (i < 4u); (i++)) {
        snprintf(t, sizeof t, "[%c] %c  %s",
                 ((attr_bits & attr_rows[i].bit) ? 'x' : ' '), attr_rows[i].key,
                 attr_rows[i].label);
        text_puts_clip(
            (x + 4), ((y + 3u) + i), t, (w - 6u),
            ((i == attr_sel) ? (uint32_t)(C_BOX | TATTR_REVERSE) : C_BOX));
    }
    text_puts((x + 2), (y + 8), "Up/Down  Space or R/H/S/A  Enter = write  ESC",
              C_BOX);
    filer_frame(x, y, w, h);
}

// 名前を打つ窓（2026-10-24）: 題・いまの名前（入りきらなければ後ろの 64 桁）・案内
static void draw_name_dialog(void) {
    const unsigned w = 72, h = 6, x = (((TEXT_COLS - w) / 2u)),
                   y = ((LIST_TOP + 6u));
    dlg_box(
        x, y, w, h,
        (name_time
             ? L("時刻を合わせる（日本時間。NTP で合わせられませんでした）")
             : (name_arc
                    ? L("書庫の名前（印の付いた項目、無ければカーソルの項目を入れる）")
                    : (name_cmd
                           ? L("起動のパラメタ")
                           : (name_ren ? L("名前を変える")
                                       : (name_dir ? L("新しいフォルダ")
                                                   : L("新しいファイル")))))));
    text_puts((x + 2u), (y + 2u),
              (name_time ? L("時刻:") : (name_cmd ? L("実行:") : L("名前:"))),
              C_BOX);
    const unsigned fw = ((w - 10u)); // 名前の欄（桁）
    for (unsigned k = 0; (k < fw); (k++))
        text_put(((x + 8u) + k), (y + 2u), ' ', C_NAME_FIELD);
    imecand_sync(); // 変換した直後は先頭の文節を選ぶ
    const char *pre = ((ime_composing() ? ime_preedit() : NULL));
    if ((name_cur > name_len))
        name_cur = name_len;
    // カーソルの前を、未確定の文字列とカーソルの後ろの少しが入るだけ見せる（長ければ頭を落とす。2026-11-16 にカーソルを動かせるように）
    const unsigned room = ((((fw - 1u) - ((pre && (*pre)) ? 8u : 0u)) - 4u));
    unsigned st = 0, cells = 0;
    for (unsigned i = 0; (i < name_cur); (i = name_next(i))) {
        uint32_t cp = (uint8_t)name_buf[i];
        if ((cp >= 0x80u)) {
            const unsigned nb = ((((cp & 0xE0u) == 0xC0u)
                                      ? 2u
                                      : (((cp & 0xF0u) == 0xE0u) ? 3u : 4u)));
            cp &= (((nb == 2u) ? 0x1Fu : ((nb == 3u) ? 0x0Fu : 0x07u)));
            for (unsigned k = 1; (k < nb); (k++))
                cp = (((cp << 6) | ((uint8_t)name_buf[(i + k)] & 0x3Fu)));
        }
        cells += (((cp < 0x80u) ? 1u : text_cell_width(cp)));
    }
    while (((cells > room) && (st < name_cur))) { // 頭から落とす
        const unsigned nx = name_next(st);
        uint32_t cp = (uint8_t)name_buf[st];
        cells -= (((cp < 0x80u) ? 1u : (((nx - st) >= 3u) ? 2u : 1u)));
        st = nx;
    }
    char before[sizeof name_buf];
    memcpy(before, (name_buf + st), (name_cur - st));
    before[(name_cur - st)] = 0;
    unsigned used =
        text_puts_clip((x + 8u), (y + 2u), before, (fw - 1u), C_NAME_FIELD);
    unsigned anchor = (((x + 8u) + used));
    if ((pre && (*pre)))
        used += imecand_inline(((x + 8u) + used), (y + 2u), pre,
                               ((fw - 1u) - used), (C_NAME_FIELD | TATTR_UNDER),
                               (&anchor)); // 変換中は文節ごと（2026-11-15）
    if ((used <
         (fw -
          1u))) { // カーソル: 後ろに字があればその字を反転して点滅、終わりなら _
        if ((name_cur < name_len)) {
            char one[8];
            const unsigned nx = name_next(name_cur);
            memcpy(one, (name_buf + name_cur), (nx - name_cur));
            one[(nx - name_cur)] = 0;
            const unsigned cw = text_puts_clip(
                ((x + 8u) + used), (y + 2u), one, ((fw - 1u) - used),
                ((C_NAME_FIELD | TATTR_REVERSE) | TATTR_BLINK));
            used += cw;
            if ((used < (fw - 1u)))
                (void)text_puts_clip(((x + 8u) + used), (y + 2u),
                                     (name_buf + nx), ((fw - 1u) - used),
                                     C_NAME_FIELD);
        } else
            text_put(((x + 8u) + used), (y + 2u), '_',
                     (C_NAME_FIELD | TATTR_BLINK));
    }
    text_puts_clip(
        (x + 2u), (y + 4u),
        (name_time
             ? L("年-月-日 時:分  Enter 合わせる  ESC そのまま")
             : (name_arc
                    ? L("Enter 圧縮する  ←→ 動かす  BS / Del 消す  ESC やめる")
                    : (name_cmd
                           ? L("Enter 走らせる  ←→ 動かす  BS / Del 消す  ESC やめる")
                           : (name_ren
                                  ? L("Enter 変える  ←→ 動かす  BS / Del 消す  ESC やめる")
                                  : L("Enter 作る  ←→ 動かす  BS / Del 消す  ESC やめる"))))),
        (w - 16u), C_DIM_BOX);
    text_puts(((x + w) - 13u), (y + 4u), "IME", C_DIM_BOX);
    text_puts(((x + w) - 8u), (y + 4u), ime_state_label(), C_DIM_BOX);
    unsigned px, py, pw, ph;
    imecand_draw(anchor, (y + 2u), (&px), (&py), (&pw),
                 (&ph)); // 候補の窓（変換中だけ。2026-11-15）
}

// 消す確かめの窓（2026-10-24、2026-11-09 に複数・フォルダの中身ごとへ）: 名前（複数なら数）と、「はい」「いいえ」
static void draw_delete_dialog(void) {
    const unsigned w = 64, h = 8, x = (((TEXT_COLS - w) / 2u)),
                   y = ((LIST_TOP + 5u));
    dlg_box(x, y, w, h, L("消す"));
    char what[80];
    if ((del_count == 1))
        snprintf_clip(what, sizeof what, "%s", name_buf);
    else
        snprintf(what, sizeof what, "%u %s", del_count, L("個の項目"));
    text_puts_clip((x + 2u), (y + 2u), what, (w - 4u), (C_BOX | TATTR_BOLD));
    const char *line =
        ((del_has_dir ? L("フォルダは中身ごと消します。よろしいですか？")
                      : L("このファイルを消しますか？")));
    text_puts_clip((x + 2u), (y + 3u), line, (w - 4u), C_BOX);
    if (del_has_dir)
        text_puts_clip(
            (x + 2u), (y + 4u),
            L("（元に戻せません。フォルダの中のファイルも消えます）"), (w - 4u),
            (C_BOX | TATTR_BOLD));
    dlg_buttons(x, (y + 5u), w, L("[ はい (Y) ]"), L("[ いいえ (N) ]"),
                del_sel);
    // 案内は枠の下の行（y + h - 1）に描かない（線の属性が消える。2026-12-05）
    text_puts((x + 2u), (y + 6u), "Left / Right  Enter  Y / N  ESC", C_DIM_BOX);
}

// ZMODEM の間は下書きを返す（次の draw が取り直す）。SRAM の空きを約 14KB 増やす（2026-10-30）
static void compose_free(void) {
    if ((!compose))
        return;
    text_compose_drop(
        compose); // 描いている途中なら下書きを外す（返した置き場へ書き続けない。2026-11-07）
    if (compose_psram)
        app_free_psram(compose);
    else
        app_free(compose);
    compose = NULL;
    compose_psram = false;
}
void filer_release_compose(void) {
    compose_free();
}
static void draw(void) {
    if ((fvgm_active() &&
         fvgm_mode7())) { // VGM のモード 7: 一覧を描かず、CD と同じ文字だけ
        fvgm_draw();
        log_state();
        return;
    }
    if (((view == VIEW_CDPLAY) &&
         cd_mode7)) { // CD のモード 7: テキストの 3 行と下 2 行だけ
        // 画面全体を消さない（2026-11-28: 消すと字のある行が 1 フレーム以上消えて映り、ちらついた）。間の 3〜22 行目だけ空にする
        // （凡例を閉じたあとの残りを消す。もともと空の行は書き替えにならない）
        for (unsigned y = 3u; ((y <= 22u) && (!cd_help)); (y++))
            text_clear_row(y, TATTR_CLEAR);
        draw_cd_screen();
        if (cd_help)
            draw_cd_help();
        log_state();
        return;
    }
    if ((!compose)) {
        // 下書きは PSRAM に取る（IME のぶん SRAM が細い。書くのはアプリ時間だけ。2026-11-03）
        compose = app_alloc_psram_high(TEXT_COMPOSE_BYTES, 4, "filer compose");
        compose_psram = ((compose != NULL));
        if ((!compose))
            compose = app_alloc(TEXT_COMPOSE_BYTES, 4, "filer compose");
    }
    text_compose_begin(compose); // 変わったセルだけを展開の対象にする
    text_clear(TATTR_CLEAR);
    if (ftree_active()) {
        // ツリーを開くときに本体一覧を返しているので、一覧を読むヘッダは描かない（2026-10-29）
        char h[TEXT_COLS + 1];
        snprintf_clip(h, sizeof h,
                      "Copy destination   source %c:/%s   (ESC: cancel)",
                      ((cur >= 0) ? drive_letter((unsigned)cur) : '?'), path);
        text_puts_clip(1, 0, h, (TEXT_COLS - 2u), C_TITLE);
    } else {
        draw_header();
        const unsigned n = view_count();
        for (unsigned k = 0; ((k < PAGE) && ((top + k) < n)); (k++))
            draw_item((top + k), ((k / LIST_ROWS) * COL_W),
                      (LIST_TOP + (k % LIST_ROWS)));
    }
    draw_fkeys();
    draw_line28();
    draw_rev();
    if (name_input)
        draw_name_dialog(); // 名前を打つ窓（新しいファイル・フォルダ・名前の変更。2026-10-24 に窓にした）
    else if (del_confirm)
        draw_delete_dialog(); // 消す確かめの窓（2026-10-24）
    else
        draw_msg_box(); // 知らせの窓
    if (settings_menu)
        draw_settings();
    else if (reboot_menu)
        draw_reboot();
    else if (fsck_menu)
        draw_fsck();
    else if (attr_menu)
        draw_attr_menu();
    else if (drive_menu)
        draw_drive_menu();
    else if (ctx_menu)
        draw_ctx_menu();
    else if (show_help)
        draw_help();
    else if (show_attr)
        draw_attr_sample();
    else if (show_edid)
        draw_edid();
    else if (show_usbep)
        draw_usbep();
    if (ftree_active())
        ftree_draw(); // コピー・移動の行き先を選ぶ窓（2026-10-18）
    else if (fjob_active())
        fjob_draw(); // まとめてのコピー・移動の進み
    else if (frender_active())
        frender_draw(); // WAV 書き出しの進み（Alt+F8）
    else if (farc_active())
        farc_draw(); // 書庫の中・展開・圧縮（2026-11-17）
    if (fsmf_active())
        fsmf_draw(); // SMF プレイヤー
    if (fvgm_active())
        fvgm_draw(); // VGM プレイヤー（内蔵、2026-11-09）
#if SGNANO_RUBY
    if (fshot_active())
        fshot_draw(); // FB を PNG で保存
#endif
    text_compose_end();
    settings_dirty = false;
    usbep_dirty = false;
    drive_dirty = false;
    ctx_dirty = false;
    fkey_dirty = false;
    log_state();
}

// ---- 操作 ----
// 一覧を読み直す前に、いまのカーソルの名前と番号を覚える（読み直したらそこへ戻す。2026-10-09）
static void remember_cursor(void) {
    if (((!list_valid) || cd_tracks()))
        return;
    select_idx = cursor;
    if (((!in_root()) && (cursor == 0))) {
        snprintf(select_after, sizeof select_after, "..");
        return;
    } // 見つからないので番号 0 へ
    const unsigned k = ((cursor - (in_root() ? 0u : 1u)));
    if ((k < fl.lst.n))
        snprintf(select_after, sizeof select_after, "%s", fl_name(k));
}

static void go_into(const char *name) {
    cur_auto = false;
    const size_t l = strlen(path), m = strlen(name);
    if ((((l + m) + 2u) > sizeof path)) {
        set_msg("the path is too long");
        return;
    }
    if (l)
        path[l] = '/';
    memcpy(((path + l) + (l ? 1u : 0u)), name, (m + 1u));
    cursor = ((top = 0));
    select_after[0] = 0; // 新しいフォルダは先頭から
    want_list = true;
}

static void go_up(void) {
    if (in_root())
        return;
    char *s = strrchr(path, '/');
    const char *last = ((s ? (s + 1) : path));
    snprintf(select_after, sizeof select_after, "%.127s", last);
    if (s)
        *s = 0;
    else
        path[0] = 0;
    cursor = ((top = 0));
    want_list = true;
}

static void select_drive_for_io(void) {
    usbfat_quiet = true;
    const bool is_iso =
        (((drives[cur].kind == DRV_CD) || (drives[cur].kind == DRV_VCD)));
    if (is_iso) {
        isofs_use_vimg(
            ((drives[cur].kind == DRV_VCD) ? (int)drives[cur].idx : -1));
    }
    fsrc_use_iso(is_iso); // データの CD / 仮想 CD は ISO9660 から読む
    const bool fsv =
        (((drives[cur].kind == DRV_MSC) &&
          ((drives[cur].pfs == PFS_EXFAT) || (drives[cur].pfs == PFS_NTFS))));
    fsrc_use_fs(
        (fsv ? fs_vol(0)
             : NULL)); // exFAT・NTFS（一覧を読んだときに開いたボリューム）
    if ((((drives[cur].kind == DRV_MSC) || (drives[cur].kind == DRV_SYS)) ||
         (drives[cur].kind == DRV_VFD))) {
        usbfat_use_msc(drives[cur].idx);
        usbfat_use_part_lba(drives[cur].plba);
    } else
        usbfat_use_floppy(true);
}

static void open_png(const char *full) {
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    filer_leave(); // 一覧と下書きの置き場を返す（解読に 64KB ほど要る）
    relist_after_view =
        true; // 戻ったら一覧を読み直す（カーソルは開いたファイルへ）
    remember_cursor();
    select_drive_for_io();
    const char *why = NULL;
    if (fpng_open(full, (&why))) {
        view = VIEW_IMAGE;
        text_enable(false); // 画像を見せる（キーを押すとファイラーに戻る）
        set_msg("image: opening...");
        return;
    }
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "image: %s", why);
    set_msg(m);
}

// ファイルを開く前に一覧と下書きの置き場を返す（32KB の読み出しリングを先に取れるように。2026-10-30）。
// 名前は呼び手が写してから呼ぶこと（一覧の pool を指しているため）。
static void release_bufs_for_open(void) {
    remember_cursor();
    select_drive_for_io();
    release_bufs();
}
static void reopen_list_after_failure(void) {
    want_list = true;
    relist_after_view = true;
    dirty = true;
}

#if SGNANO_RUBY
static bool editor_write(const char *p, uint32_t size,
                         uint32_t (*pull)(uint8_t *, uint32_t),
                         void (*done)(bool, const char *));
static void release_bufs(void);
static bool cur_is_fs(void);

// M: カーソルの .rb をコンパイルして、同じフォルダに .mrb を書き出す（2026-10-11）。同じ名前は置き換える
static void compile_ruby(void) {
    if (((((cur < 0) || (!list_valid)) || cd_tracks()) ||
         (drives[cur].kind == DRV_CD))) {
        set_msg("mrbc: choose a .rb file on a writable drive");
        return;
    }
    if (((!in_root()) && (cursor == 0)))
        return;
    const unsigned k = ((cursor - (in_root() ? 0u : 1u)));
    if (((k >= fl.lst.n) || (fl_ent(k)->attr & USBFAT_ATTR_DIR))) {
        set_msg("mrbc: choose a .rb file");
        return;
    }
    const char *name = fl_name(k);
    const char *dot = strrchr(name, '.');
    if (((!dot) ||
         (((strcmp(dot, ".rb") && strcmp(dot, ".RB")) && strcmp(dot, ".Rb")) &&
          strcmp(dot, ".rB")))) {
        set_msg("mrbc: choose a .rb file");
        return;
    }
    if ((cur_is_fs() && (!fs_writable(fs_vol(0))))) {
        set_msg("mrbc: the drive is read-only");
        return;
    }
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    char *full = PS->open_full;
    snprintf(full, sizeof PS->open_full, "%s%s%s", path, (path[0] ? "/" : ""),
             name);
    char out[300]; // rb_open が写す
    snprintf(out, sizeof out, "%s%s%.*s.mrb", path, (path[0] ? "/" : ""),
             (int)(dot - name), name);
    char name_copy[256];
    snprintf(name_copy, sizeof name_copy, "%s", name);
    const uint32_t size = fl_ent(k)->size;
    // 走らせないので画面モードは変えず、FB を隠すだけ（エディタと同じ）。表示経路を作り直さないので、モニタの同期も途切れない
    release_bufs_for_open(); // 32KB の読み出しリングを先に取れるように
    const rb_run_opts_t o = {
        .mode = screen_get_mode(), .mrb_out = out, .writer = editor_write};
    const char *why = NULL;
    if (rb_open(full, name_copy, size, (&o), (&why))) {
        show_help = false;
        drive_menu = false;
        view = VIEW_RUBY;
        relist_after_view = true;
        return;
    }
    reopen_list_after_failure();
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "mrbc: %s", (why ? why : "could not open"));
    set_msg(m);
}

#if SGNANO_RUBY
// Alt+PrintScreen / Alt+F5: いま見えている画面（FB・テキスト・ローレゾ・カーソルを合成したもの）を PNG で保存。
// 【2026-11-27】SGX（sgsh / tracker / SGCALC 等）および 3 言語（Ruby / Python / BASIC）の実行中も、
// 進捗窓を出さないサイレントモード（fshot_start_ex(..., true, ...)）で撮影できるよう対応。
static void shot_key(void) {
    const char *what = "screen -> PNG";
    char m[TEXT_COLS + 1];
    const bool live = (((rb_active() || py_active()) || sgx_active()));
    if ((fshot_active() || ((!live) && fl.busy))) {
        if ((!live))
            set_msg("busy");
        else
            printf("[filer] %s: busy\n", what);
        return;
    }
    char cwd[264];
    cwd[0] = 0;
    if ((((cur >= 0) && (!cd_tracks())) && (drives[cur].kind != DRV_CD)))
        filer_cwd(cwd, sizeof cwd);
    if (((!cwd[0]) || (!rbfs_writable(cwd)))) {
        if (live)
            snprintf(cwd, sizeof cwd, "S:/");
        else {
            snprintf(m, sizeof m, "%s: choose a folder on a writable drive",
                     what);
            set_msg(m);
            return;
        }
    }
    if ((!live))
        select_drive_for_io();
    const char *why = NULL;
    if ((!fshot_start_ex(cwd, live, (&why)))) {
        snprintf(m, sizeof m, "%s: %s", what, (why ? why : "could not start"));
        if (live)
            printf("[filer] %s\n", m);
        else
            set_msg(m);
        return;
    }
    if (live)
        printf("[filer] %s: capturing -> %s\n", what, cwd);
}
#endif

#if SGNANO_RUBY
// シェル（sgsh）の screenshot や遠隔 SHOT から（2026-11-01 / 2026-11-27 実行中対応）
static volatile bool shot_req;
static char shot_dir[264];
void filer_request_shot(const char *dir) {
    snprintf(shot_dir, sizeof shot_dir, "%s", dir);
    shot_req = true;
}
bool filer_shot_busy(void) {
    return ((shot_req || fshot_active()));
}
static void shot_request_app_time(void) {
    if ((!shot_req))
        return;
    shot_req = false;
    const bool live = (((rb_active() || py_active()) || sgx_active()));
    const char *why = NULL;
    if ((fshot_active() || (!fshot_start_ex(shot_dir, live, (&why)))))
        printf("[filer] screenshot: %s\n", (why ? why : "busy"));
    else if (live)
        printf("[filer] screenshot: capturing -> %s\n", shot_dir);
}
#endif

// ZMODEM（2026-10-16、fzm.c）。R: PC から受け取っていまのフォルダへ（同じ名前は置き換える）。S: カーソルのファイルを PC へ
static void zm_receive_key(void) {
    if (sgremote_key_blocked()) {
        set_msg("ZMODEM: wait a moment");
        return;
    }
    if (((((cur < 0) || (!list_valid)) || cd_tracks()) ||
         (drives[cur].kind == DRV_CD))) {
        set_msg("ZMODEM receive: choose a folder on a writable drive");
        return;
    }
    if ((cur_is_fs() && (!fs_writable(fs_vol(0))))) {
        set_msg("ZMODEM receive: the drive is read-only");
        return;
    }
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    char cwd[264];
    filer_cwd(cwd, sizeof cwd);
    select_drive_for_io();
    const char *why = NULL;
    // 受け場（約 20KB）のため、下書きの置き場を返す（遠隔コマンドの ZPUT と同じ。2026-11-01: キーの道だけ返しておらず始まらなかった）。
    // それでも取れなければ一覧の置き場も返す（受け取ったら読み直す）
    compose_free();
    bool ok = fzm_start_receive(cwd, (&why));
    if (((!ok) && app_sram_reclaim()))
        ok = fzm_start_receive(cwd, (&why));
    if ((!ok)) {
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "ZMODEM: %s", (why ? why : "could not start"));
        set_msg(m);
        return;
    }
    show_help = false;
    drive_menu = false;
    char s[TEXT_COLS + 1];
    fzm_status(s, sizeof s);
    set_msg(s);
}

static void zm_send_key(void) {
    if (sgremote_key_blocked()) {
        set_msg("ZMODEM: wait a moment");
        return;
    }
    if ((((cur < 0) || (!list_valid)) || cd_tracks())) {
        set_msg("ZMODEM send: choose a file");
        return;
    }
    if (((!in_root()) && (cursor == 0))) {
        set_msg("ZMODEM send: choose a file");
        return;
    }
    const unsigned k = ((cursor - (in_root() ? 0u : 1u)));
    if (((k >= fl.lst.n) || (fl_ent(k)->attr & USBFAT_ATTR_DIR))) {
        set_msg("ZMODEM send: choose a file (not a folder)");
        return;
    }
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    char cwd[264], abs[300];
    filer_cwd(cwd, sizeof cwd);
    char name
        [128]; // 一覧の置き場を返すことがあるので、名前と大きさ・日時を先に写す
    snprintf(name, sizeof name, "%s", fl_name(k));
    const uint32_t size = fl_ent(k)->size, mtime = fl_ent(k)->mtime;
    snprintf(abs, sizeof abs, "%s%s%s", cwd,
             ((cwd[0] && (cwd[(strlen(cwd) - 1)] == '/')) ? "" : "/"), name);
    select_drive_for_io();
    const char *why = NULL;
    compose_free(); // 受け場のため（上の受け取りと同じ。2026-11-01）
    bool ok = fzm_start_send(abs, name, size, mtime, (&why));
    if (((!ok) && app_sram_reclaim()))
        ok = fzm_start_send(abs, name, size, mtime, (&why));
    if ((!ok)) {
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "ZMODEM: %s", (why ? why : "could not start"));
        set_msg(m);
        return;
    }
    show_help = false;
    drive_menu = false;
    char s[TEXT_COLS + 1];
    fzm_status(s, sizeof s);
    set_msg(s);
}

static bool can_write_here(void);
static int cursor_file(void);
// ---- 分割と結合（2026-10-24、fsplit.c。7-Zip の無圧縮の分割の形）: Ctrl+F11 でカーソルのファイルを 4MB ずつ name.001 .. に、
// Ctrl+F12 でカーソルの name.001 から順につないで name に。同じフォルダに書く。FAT だけ ----
static void split_join_key(bool join) {
    const int k = cursor_file();
    if (((k < 0) || (fl_ent((unsigned)k)->attr & USBFAT_ATTR_DIR))) {
        set_msg((join ? "join: choose a .001 file" : "split: choose a file"));
        return;
    }
    if ((!can_write_here())) {
        set_msg((join ? "join: only on a FAT / exFAT / NTFS drive"
                      : "split: only on a FAT / exFAT / NTFS drive"));
        return;
    }
    if ((((fio_wr_busy || fl.busy) || fload_active()) || fsplit_active())) {
        set_msg("the drive is busy");
        return;
    }
    char cwd[264], abs[264 + 132];
    filer_cwd(cwd, sizeof cwd);
    snprintf(abs, sizeof abs, "%s%s%s", cwd,
             ((cwd[0] && (cwd[(strlen(cwd) - 1)] == '/')) ? "" : "/"),
             fl_name((unsigned)k));
    const char *why = NULL;
    remember_cursor();
    release_bufs(); // 一覧の置き場を返す（読み書きの受け場 32KB を SRAM に取るため。2026-10-31: 一覧を持ったままだと取れなかった）。終われば読み直す
    if ((!fsplit_start(abs, join, FSPLIT_PART_DEFAULT, (&why)))) {
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "%s: %s", (join ? "join" : "split"),
                 (why ? why : "could not start"));
        set_msg(m);
        want_list = true;
        return;
    }
    set_msg((join ? "joining..." : "splitting..."));
    char l[sizeof abs + 24];
    snprintf(l, sizeof l, "[filer] %s %s", (join ? "join" : "split"), abs);
    fio_log(l);
}

#if SGNANO_RUBY
// Doom（2026-10-24）: 外部ストレージの DoomFiles（Doom・Ultimate Doom の形）か Doom2Files（Doom II の形）の中の IWAD を Enter で。
// 揃っているもの（知っている名前の IWAD）だけ起動する。プログラムは外部実行ファイル DOOM.SGX（apps/doom、docs/sgx_abi.md）で、
// WAD と同じフォルダか、その親のフォルダに置く。"DOOM.SGX -iwad <WAD>" で走らせる（実行の段取りは Ruby と同じ rbrun）
static const char *const doom1_iwads[] = {
    "freedoom1.wad", "doom.wad", "doomu.wad", "doom1.wad",
    NULL}; // 市販版（2026-10-24）: Doom・Ultimate・シェアウェア
static const char *const doom2_iwads[] = {"freedoom2.wad", "doom2.wad",
                                          "plutonia.wad", "tnt.wad",
                                          NULL}; // Doom II・Final Doom
static bool name_ieq(const char *a, const char *b) {
    while ((((*a) && (*b)) && (((*a) | 0x20) == ((*b) | 0x20)))) {
        a++;
        b++;
    }
    return (((!(*a)) && (!(*b))));
}
static void open_doom(const char *name) {
    const char *folder = strrchr(path, '/');
    folder = ((folder ? (folder + 1) : path));
    const bool d1 = name_ieq(folder, "DoomFiles"),
               d2 = name_ieq(folder, "Doom2Files");
    if (((!d1) && (!d2))) {
        set_msg("Doom: put the IWAD in a DoomFiles or Doom2Files folder");
        return;
    }
    bool known = false;
    for (const char *const *w = (d1 ? doom1_iwads : doom2_iwads); (*w); (w++))
        if (name_ieq(name, (*w)))
            known = true;
    if ((!known)) {
        set_msg((
            d1 ? "Doom: DoomFiles takes freedoom1 / doom / doomu / doom1.wad"
               : "Doom: Doom2Files takes freedoom2 / doom2 / plutonia / tnt.wad"));
        return;
    }
    if ((drives[cur].kind == DRV_SYS)) {
        set_msg("Doom: put the game files on external storage, not S:");
        return;
    }
    if ((drives[cur].kind == DRV_CD)) {
        set_msg(
            "Doom: the IWAD must be on a FAT / exFAT / NTFS drive (not a CD)");
        return;
    }
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    char cwd[264], abs[264 + 64];
    filer_cwd(cwd, sizeof cwd);
    snprintf(abs, sizeof abs, "%s%s%s", cwd,
             ((cwd[0] && (cwd[(strlen(cwd) - 1)] == '/')) ? "" : "/"), name);
    // DOOM.SGX: WAD と同じフォルダ（一覧にあれば大きさも分かる）、無ければ親のフォルダ（大きさは上限で読む）
    char prog[300], pname[64];
    uint32_t psize = ((1024u * 1024u));
    bool here = false;
    for (unsigned i = 0; (i < fl.lst.n); (i++))
        if (name_ieq(fl_name(i), "DOOM.SGX")) {
            here = true;
            psize = fl_ent(i)->size;
            snprintf(pname, sizeof pname, "%s", fl_name(i));
            break;
        }
    if (here)
        snprintf_clip(prog, sizeof prog, "%s%s%s", path, (path[0] ? "/" : ""),
                      pname);
    else {
        const char *sl = strrchr(path, '/');
        snprintf(prog, sizeof prog, "%.*s%sDOOM.SGX",
                 (sl ? (int)(sl - path) : 0), path, (sl ? "/" : ""));
        snprintf(pname, sizeof pname, "../DOOM.SGX");
    }
    release_bufs_for_open(); // 32KB の読み出しリングを先に取れるように
    rb_run_opts_t o = {.mode = SCREEN_TEXT, .argc = 2, .argv = {"-iwad", abs}};
    const char *why = NULL;
    if (rb_open(prog, pname, psize, (&o), (&why))) {
        show_help = false;
        drive_menu = false;
        view = VIEW_RUBY;
        relist_after_view = true;
        return;
    }
    reopen_list_after_failure();
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "Doom: %s (DOOM.SGX)",
             (why ? why : "could not start"));
    set_msg(m);
}
#endif

// Ruby のソース（.rb）・バイトコード（.mrb）を走らせる（2026-10-11、SPEC_mruby.md）。画面はモード1、終わったら何かキーで戻る
// 遠隔コマンド FSEL（2026-10-31、ファイラーの試しの口）: full のドライブ・フォルダを選んで一覧を読み直し、カーソルを名前に合わせる。
// 名前が無ければ（"S:/dir/" や "S:/dir"）そのフォルダを開くだけ。アプリのタスクから（遠隔コマンドの上）
bool filer_select_path(const char *full, bool open_dir) {
    const char drv = rb_path_drive(full);
    const int di = ((drv ? drive_index(drv) : -1));
    if ((((di < 0) || (view != VIEW_NONE)) || fl.busy))
        return false;
    cur = di;
    cur_drv = drives[cur];
    cur_auto = false;
    cur_ready = drives[cur].ready;
    drive_menu = false;
    const char *p = full;
    if ((p[0] && (p[1] == ':')))
        p += 2;
    while (((*p) == '/'))
        p++;
    snprintf(path, sizeof path, "%s", p);
    size_t l = strlen(path);
    while ((l && (path[(l - 1)] == '/')))
        path[(--l)] = 0;
    select_after[0] = 0;
    if ((!open_dir)) {
        char *slash = strrchr(path, '/');
        snprintf(select_after, sizeof select_after, "%.127s",
                 (slash ? (slash + 1) : path));
        if (slash)
            *slash = 0;
        else
            path[0] = 0;
    }
    cursor = ((top = 0));
    list_valid = false;
    toc_n = 0;
    want_list = true;
    dirty = true;
    return true;
}

bool filer_run_ruby(const char *full, const char *name, uint32_t size) {
    return filer_run_ruby_args(full, name, size, 0, NULL);
}
// 引数つき（2026-10-31、遠隔コマンドの RBRUN パス<TAB>引数…。外部実行ファイルの argv[1..] になる。4 つまで、rb_open が写す）
bool filer_run_ruby_args(const char *full, const char *name, uint32_t size,
                         int argc, const char *const *argv) {
    // 遠隔実行でも、そのファイルのあるドライブ・フォルダを選ぶ（fload_open は選択中のドライブから読む）
    const char drv = rb_path_drive(full);
    const int di = ((drv ? drive_index(drv) : -1));
    if ((di >= 0)) {
        cur = di;
        cur_drv = drives[cur];
        cur_auto = false;
        cur_ready =
            drives[cur].ready; // 控えも替える（2026-11-01: cur だけ替えていて、
        // ドライブの見直しで控えの A: へ戻り「A:/testapp」の 0 件で止まった）
        const char *p = full;
        if ((p[0] && (p[1] == ':')))
            p += 2;
        if (((*p) == '/'))
            p++;
        snprintf(path, sizeof path, "%s", p);
        char *slash = strrchr(path, '/');
        if (slash)
            *slash = 0;
        else
            path[0] = 0;
        select_drive_for_io();
    }
    release_bufs_for_open(); // 32KB の読み出しリングを先に取れるように
    rb_run_opts_t o = {.mode = SCREEN_TEXT};
    for (int i = 0; ((argv && (i < argc)) && (i < 4)); (i++))
        o.argv[(o.argc++)] = argv[i];
    const char *why = NULL;
    const char *rel = full; // fload_open は選択中のドライブからの相対パスを読む
    if ((rel[0] && (rel[1] == ':'))) {
        rel += 2;
        if (((*rel) == '/'))
            rel++;
    }
    if (rb_open(rel, name, size, (&o),
                (&why))) { // ファイルを書いたかもしれない: 戻ったら読み直す
        show_help = false;
        drive_menu = false;
        view = VIEW_RUBY;
        relist_after_view = true;
        return true;
    }
    printf("[ruby] run failed: %s\n", (why ? why : "could not open"));
    reopen_list_after_failure();
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "ruby: %s", (why ? why : "could not open"));
    set_msg(m);
    return false;
}
// 拡張子と起動するプログラムの対応表（2026-11-06、ユーザー指示。S:/SystemSettings/FileTypes.cfg、fassoc.c）。
// 当たれば、そのプログラムに選んだファイルを引数で渡して走らせ、true を返す（当たらなければ false: 組み込みの開き方へ）。
// .sgx はファイルから直に読む（どのドライブでもよい）。.rb / .mrb / .bas / .sgb は filer_run_ruby_args（そのフォルダを選んで読む）なので、
// 終わったら元のフォルダとカーソルへ戻す（assoc_back）。.py はファイラーから引数を渡す口がまだ無いので断る
static bool run_assoc(const char *name, const char *file_abs, int argc,
                      bool popup);
static void ctx_cmd_run(void);
static void time_set_enter(void);
static bool open_by_type(const char *name, uint32_t size) {
    const char *dot = strrchr(name, '.');
    if ((((!dot) || (!dot[1])) || (strlen((dot + 1)) >= 12)))
        return false;
    char cwd[264], file_abs[264 + 132];
    filer_cwd(cwd, sizeof cwd);
    snprintf(file_abs, sizeof file_abs, "%s%s%s", cwd,
             ((cwd[0] && (cwd[(strlen(cwd) - 1)] == '/')) ? "" : "/"), name);
    char *prog =
        PS->assoc_prog; // rb_open が写すまで生きていればよい（PSRAM のファイラーの状態）
    char (*args)[200] = PS->assoc_args;
    int argc = 0;
    if ((!fassoc_lookup((dot + 1), file_abs, prog, sizeof PS->assoc_prog, args,
                        (&argc))))
        return false;
    (void)size;
    return run_assoc(name, file_abs, argc, false);
}
// PS->assoc_prog / assoc_args に入ったプログラムと引数を走らせる（対応表とコンテキストメニューの共通の後半）。いつも true
static bool run_assoc(const char *name, const char *file_abs, int argc,
                      bool popup) {
    char *prog = PS->assoc_prog;
    char (*args)[200] = PS->assoc_args;
    const char *av[FASSOC_ARGS];
    for (int i = 0; (i < argc); (i++))
        av[i] = args[i];
    const char *pd = strrchr(prog, '.');
    char px[8] = {0};
    for (unsigned i = 0; ((pd && ((i + 1u) < sizeof px)) && pd[(1 + i)]); (i++))
        px[i] = (char)(((pd[(1 + i)] >= 'A') && (pd[(1 + i)] <= 'Z'))
                           ? (pd[(1 + i)] + 32)
                           : pd[(1 + i)]);
    char m[TEXT_COLS + 1];
    printf("[assoc] %s -> %s (%d args)\n", file_abs, prog, argc);
    if (fl.busy) {
        set_msg("busy");
        return true;
    }
    const char *why = NULL;
    if ((!strcmp(px, "sgx"))) {
        release_bufs_for_open();
        rb_run_opts_t o = {
            .mode = SCREEN_TEXT,
            .popup =
                popup}; // popup: ファイラーの画面の上の窓で（コンテキストメニューの !）
        for (int i = 0; (i < argc); (i++))
            o.argv[(o.argc++)] = av[i];
        if (rb_open(prog, prog, 0, (&o), (&why))) {
            show_help = false;
            drive_menu = false;
            view = VIEW_RUBY;
            relist_after_view = true;
            return true;
        }
        reopen_list_after_failure();
    } else if (((((!strcmp(px, "rb")) || (!strcmp(px, "mrb"))) ||
                 (!strcmp(px, "bas"))) ||
                (!strcmp(px, "sgb")))) {
        assoc_back.on = true;
        assoc_back.cur = cur;
        assoc_back.drv = cur_drv;
        assoc_back.autosel = cur_auto;
        assoc_back.ready = cur_ready;
        snprintf(assoc_back.dir, sizeof assoc_back.dir, "%s", path);
        snprintf(assoc_back.sel, sizeof assoc_back.sel, "%s", name);
        const char *sl = strrchr(prog, '/');
        if (filer_run_ruby_args(prog, (sl ? (sl + 1) : prog), (1024u * 1024u),
                                argc, av))
            return true; // 大きさは上限（読み込みは上限まで）
        assoc_back.on = false;
        why = "could not start";
    } else if ((!strcmp(px, "py"))) {
        why = ".py programs cannot take arguments from the filer yet";
    } else
        why = "the program must be .sgx / .rb / .mrb / .bas / .sgb";
    snprintf_clip(m, sizeof m, "%s: %s", prog, (why ? why : "could not start"));
    set_msg(m);
    return true;
}

static void open_ruby(const char *full, const char *name, uint32_t size) {
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    char name_copy[256];
    snprintf(name_copy, sizeof name_copy, "%s", name);
    filer_run_ruby(full, name_copy, size);
}

// I / Ctrl+F5: REPL（2026-10-30）。ファイルを開かず、いまのフォルダで VM を開いたまま 1 行ずつ走らせる
static void open_repl(void) {
    if (fl.busy) {
        set_msg("busy");
        printf("[filer] REPL: busy\n");
        return;
    }
    release_bufs_for_open();
    const rb_run_opts_t o = {.mode = SCREEN_TEXT};
    const char *why = NULL;
    if (rb_open_repl((&o), (&why))) {
        show_help = false;
        drive_menu = false;
        view = VIEW_RUBY;
        relist_after_view = true;
        return;
    }
    reopen_list_after_failure();
    printf("[filer] REPL: %s\n", (why ? why : "could not open"));
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "REPL: %s", (why ? why : "could not open"));
    set_msg(m);
}
#endif

// X: シェル sgsh（2026-11-01、src/shell/）。csh のサブセット、端末は VT220 の上位互換。いまのフォルダで始める
static void open_shell(void) {
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    release_bufs_for_open();
    const char *why = NULL;
    if (rb_open_shell((&why))) {
        show_help = false;
        drive_menu = false;
        view = VIEW_RUBY;
        relist_after_view = true;
        return;
    }
    reopen_list_after_failure();
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "sgsh: %s", (why ? why : "could not open"));
    set_msg(m);
}

// 起動バナーのあと、設定が boot=shell ならシェルを開く（2026-12-18 ユーザー指示。既定はファイラー）。
// ファイラータスクのアプリ時間から毎フレーム呼ぶ。設定と Startup.cfg を読み終え、ほかの画面を開いて
// いない・一覧の読み込みが終わったときに 1 回だけ開く。シェルを抜けるとファイラーに戻る。開いたら true
bool filer_boot_shell_try(void) {
    if ((!settings_boot_shell_pending()))
        return false;
    if (((settings_want() || fstartup_want()) || (view != VIEW_NONE)) ||
        (fl.busy || settings_menu))
        return false; // 設定・自動起動を読んでいる・ほかの画面がある間は待つ
    settings_boot_shell_done();
    printf("[boot] boot=shell: open sgsh\n");
    open_shell();
    return ((view == VIEW_RUBY));
}

// .CSH: シェルスクリプト（2026-12-17 ユーザー指示）。ファイラーから Enter で sgsh に source させ、
// 終わったら端末と実行時間を残して何かキーを待つ（rbrun.c の sgx_finish）
static void open_shell_script(const char *abs, const char *name) {
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    char name_copy[256];
    snprintf(name_copy, sizeof name_copy, "%s", name);
    release_bufs_for_open(); // 一覧の置き場を返すので、名前は先に写す（2026-12-17）
    const char *why = NULL;
    if (rb_open_shell_script(abs, name_copy, (&why))) {
        show_help = false;
        drive_menu = false;
        view = VIEW_RUBY;
        relist_after_view = true;
        return;
    }
    reopen_list_after_failure();
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "sgsh: %s", (why ? why : "could not open"));
    set_msg(m);
}

// 手操作の .py 起動はファイラータスク（core1）ではなく core0 のアプリ時間で行う（2026-11-04）。
// ファイラータスクの中で py_open_file を呼ぶと、読み出しが core0 の filer_work を待って
// 自分が core0 を待たせる形になり、ウォッチドッグで再起動していた（リモートの PYRUN は core0 なので無事）。
static struct {
    volatile bool pending;
    char file_path[520];
    char file_name[128];
    uint32_t size;
} py_start_req;

static void filer_request_python(const char *src_path, const char *src_name,
                                 uint32_t size) {
    snprintf(py_start_req.file_path, sizeof py_start_req.file_path, "%s",
             (src_path ? src_path : ""));
    snprintf(py_start_req.file_name, sizeof py_start_req.file_name, "%s",
             (src_name ? src_name : ""));
    py_start_req.size = size;
    __sync_synchronize();
    py_start_req.pending = true;
}

static bool filer_take_python(char *out_path, size_t path_n, char *out_name,
                              size_t name_n, uint32_t *size) {
    if ((!py_start_req.pending))
        return false;
    snprintf(out_path, path_n, "%s", py_start_req.file_path);
    snprintf(out_name, name_n, "%s", py_start_req.file_name);
    if (size)
        *size = py_start_req.size;
    py_start_req.pending = false;
    __sync_synchronize();
    return true;
}

// core0 のアプリ時間から呼ぶ（main.c の loop_once）。ファイラータスクはこの時点で待っている。
void filer_pending_python_app_time(void) {
    char p[520], n[128];
    uint32_t size = 0;
    if ((!filer_take_python(p, sizeof p, n, sizeof n, (&size))))
        return;
    const char *why = NULL;
#if SGNANO_WATCHDOG_MS
    watchdog_update();
#endif
    if (py_open_file(p, n, size, (&why))) {
        filer_begin_language();
    } else {
        reopen_list_after_failure();
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "Python: %s", (why ? why : "could not open"));
        set_msg(m);
    }
#if SGNANO_WATCHDOG_MS
    watchdog_update();
#endif
}

// P: MicroPython の REPL（2026-10-30）。端末は Ruby と同じ rbterm を使う
static void open_python_repl(void) {
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    release_bufs_for_open();
    const char *why = NULL;
    if (py_open_repl((&why))) {
        show_help = false;
        drive_menu = false;
        view = VIEW_RUBY;
        relist_after_view = true;
        return;
    }
    reopen_list_after_failure();
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "Python: %s", (why ? why : "could not open"));
    set_msg(m);
}

static void open_python_file(const char *full, const char *name,
                             uint32_t size) {
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    // ファイラーの full はドライブ内の相対パス（"testapp/x.py"）。rbfs_read は絶対パスを要る
    char abs[520], cwd[264];
    filer_cwd(cwd, sizeof cwd);
    const char drv = rb_path_drive(cwd);
    const int n = (((drv && (!rb_path_drive(full)))
                        ? snprintf(abs, sizeof abs, "%c:/%s", drv, full)
                        : snprintf(abs, sizeof abs, "%s", full)));
    if (((n < 0) || ((unsigned)n >= sizeof abs))) {
        set_msg("path too long");
        return;
    }
    release_bufs_for_open();
    // ここでは起動しない。core0 の filer_pending_python_app_time() が py_open_file を呼ぶ。
    filer_request_python(abs, name, size);
    set_msg("starting Python...");
}

// SGCALC（ファームに埋め込んだ像）を開く（2026-11-04）。file は .ods/.fods/.csv のドライブ内パス（NULL なら新規）。
static void open_sgcalc(const char *file) {
    if (((view != VIEW_NONE) || fl.busy)) {
        set_msg("busy");
        return;
    }
    char abs[520], cwd[264];
    filer_cwd(cwd, sizeof cwd);
    if ((file &&
         (*file))) { // full はドライブ内の相対パス（"testapp/x.ods"）。ドライブだけ足す
        const char drv = rb_path_drive(cwd);
        const int n = (((drv && (!rb_path_drive(file)))
                            ? snprintf(abs, sizeof abs, "%c:/%s", drv, file)
                            : snprintf(abs, sizeof abs, "%s", file)));
        if (((n < 0) || ((unsigned)n >= sizeof abs))) {
            set_msg("SGCALC: path too long");
            return;
        }
    }
    release_bufs_for_open();
    const char *why = NULL;
    if (rb_open_sgcalc(((file && (*file)) ? abs : NULL), (&why))) {
        show_help = false;
        drive_menu = false;
        view = VIEW_RUBY;
        relist_after_view = true;
        return;
    }
    reopen_list_after_failure();
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "SGCALC: %s", (why ? why : "could not start"));
    set_msg(m);
}

// ファームに埋め込んだ SGNO TRACKER を開く（2026-11-04）。file は .SGT / .SMF の絶対パス（NULL なら空の画面）。
static void open_tracker(const char *file) {
    if (((view != VIEW_NONE) || fl.busy)) {
        set_msg("busy");
        return;
    }
    release_bufs_for_open();
    const char *why = NULL;
    if (rb_open_tracker(file, (&why))) {
        show_help = false;
        drive_menu = false;
        view = VIEW_RUBY;
        relist_after_view = true;
        return;
    }
    reopen_list_after_failure();
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "TRACKER: %s", (why ? why : "could not start"));
    set_msg(m);
}

// Shift+F11・コンテキストメニューの @tracker: 選んでいる .SGT / .SMF / .MID をトラッカーで開く。それ以外は空の画面。
// （2026-11-20: .MID を足した。トラッカーは .MID も SMF として読む）
static void open_tracker_selected(void) {
    if (((view == VIEW_NONE) && list_valid)) {
        const int k = cursor_file();
        if ((k >= 0)) {
            const char *name = fl_name((unsigned)k);
            const char *dot = strrchr(name, '.');
            if ((dot &&
                 (((!strcasecmp(dot, ".SGT")) || (!strcasecmp(dot, ".SMF"))) ||
                  (!strcasecmp(dot, ".MID"))))) {
                char cwd[264], full[520];
                filer_cwd(cwd, sizeof cwd);
                snprintf(
                    full, sizeof full, "%s%s%s", cwd,
                    ((cwd[0] && (cwd[(strlen(cwd) - 1u)] == '/')) ? "" : "/"),
                    name);
                char lb[600];
                snprintf(lb, sizeof lb, "[filer] tracker %s", full);
                fio_log(lb);
                open_tracker(full);
                return;
            }
        }
    }
    open_tracker(NULL);
}

// VGM / VGZ をファーム内蔵のプレイヤーで開く（2026-11-09、ユーザー指示: ビルトイン）。
// 対応表（FileTypes.cfg）より先に見るので、外部の vgmplay.sgx が無くても鳴る。
static void open_vgm(const char *full, const char *name, uint32_t size) {
    if (((view != VIEW_NONE) || fl.busy)) {
        set_msg("busy");
        return;
    }
    char cwd[264], abs[520];
    filer_cwd(cwd, sizeof cwd);
    const char drv = rb_path_drive(cwd);
    const int n = (((drv && (!rb_path_drive(full)))
                        ? snprintf(abs, sizeof abs, "%c:/%s", drv, full)
                        : snprintf(abs, sizeof abs, "%s", full)));
    if (((n < 0) || ((unsigned)n >= sizeof abs))) {
        set_msg("VGM: path too long");
        return;
    }
    char nm[128];
    snprintf(nm, sizeof nm, "%s", name);
    release_bufs_for_open();
    const char *why = NULL;
    if ((!fvgm_open(abs, nm, size, (&why)))) {
        reopen_list_after_failure();
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "VGM: %s", (why ? why : "could not open"));
        set_msg(m);
        return;
    }
    vgm_relist = true;
    dirty = true;
}

// ---- 書庫（2026-11-17、farc.h）----
// 展開の行き先: ZIP・7z・tar は同じフォルダに書庫の名前（拡張子を落とす）のフォルダ、1 つだけの圧縮（.gz など）は同じフォルダ
static void cwd_abs(
    const char *name, char *out,
    size_t
        n) { // いまのフォルダの名前を "A:/dir/name" に（書庫の口は絶対パスを取る）
    char c[264];
    filer_cwd(c, sizeof c);
    snprintf(out, n, "%s%s%s", c,
             ((c[0] && (c[(strlen(c) - 1u)] == '/')) ? "" : "/"), name);
}
static void archive_dest(const char *full, char *dest, size_t n) {
    bool tar = false;
    const int k = arc_detect_name(full, (&tar));
    const bool container =
        ((((tar || (k == ARC_KIND_ZIP)) || (k == ARC_KIND_7Z)) ||
          (k == ARC_KIND_TAR)));
    snprintf(dest, n, "%s", full);
    char *slash = strrchr(dest, '/');
    if ((!container)) {
        if (slash)
            *slash = 0;
        return;
    }
    static const char *const X[] = {
        ".tar.gz", ".tar.bz2", ".tar.xz", ".tar.lzma", ".tgz", ".tbz2",
        ".tbz",    ".txz",     ".tlz",    ".zip",      ".7z",  ".tar"};
    const size_t l = strlen(dest);
    for (unsigned i = 0; (i < (sizeof X / sizeof X[0])); (i++)) {
        const size_t e = strlen(X[i]);
        if ((((l > e) && name_ieq(((dest + l) - e), X[i])) &&
             ((!slash) || (((dest + l) - e) > (slash + 1))))) {
            dest[(l - e)] = 0;
            return;
        }
    }
    strncat(dest, "_files", ((n - strlen(dest)) - 1u));
}
static void open_archive(const char *full, bool extract_now) {
    if (((((((fl.busy || fio_wr_busy) || fsplit_active()) || fcopy_active()) ||
           fjob_active()) ||
          fzm_active()) ||
         frender_active())) {
        set_msg("archive: the drive is busy");
        return;
    }
    char dest[264 + 262];
    archive_dest(full, dest, sizeof dest);
    if ((extract_now && (!can_write_here()))) {
        set_msg("archive: this drive cannot be written");
        return;
    }
    remember_cursor();
    release_bufs(); // 一覧の SRAM を返して、読み書きの受け場を空ける（閉じたら読み直す）
    want_list = true;
    const char *why = NULL;
    const bool ok = ((extract_now ? farc_extract(full, dest, NULL, (&why))
                                  : farc_open(full, dest, (&why))));
    if ((!ok)) {
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "archive: %s", (why ? why : "could not start"));
        set_msg(m);
    }
    dirty = true;
}
static bool same_name(const char *a, const char *b);
// 圧縮（@zip @7z @tgz @tbz2 @txz）: 印の付いた項目（無ければカーソルの項目）を、名前を打って 1 つの書庫に（2026-11-17、ユーザー指示）。
// 多項目の機能は印だけ、印が無ければカーソルの項目（2026-11-16 のユーザー指示どおり）
static void arc_compress_key(int kind, arc_fmt_t method, const char *ext) {
    if ((!can_write_here())) {
        set_msg("compress: this drive cannot be written");
        return;
    }
    if ((((((((fl.busy || fio_wr_busy) || fsplit_active()) || fcopy_active()) ||
            fjob_active()) ||
           fzm_active()) ||
          frender_active()) ||
         farc_active())) {
        set_msg("compress: the drive is busy");
        return;
    }
    unsigned nm = 0, first = 0;
    for (unsigned i = 0; (i < fl.lst.n); (i++))
        if (is_marked(i)) {
            if ((!nm))
                first = i;
            nm++;
        }
    const int k = cursor_file();
    if (((!nm) && (k < 0))) {
        set_msg("compress: choose a file or folder");
        return;
    }
    char base[200];
    if (((nm == 1) || (!nm))) {
        snprintf(base, sizeof base, "%s", fl_name((nm ? first : (unsigned)k)));
        char *dot = strrchr(base, '.');
        const bool dir = ((
            (fl_ent((nm ? first : (unsigned)k))->attr & USBFAT_ATTR_DIR) != 0));
        if ((((!dir) && dot) && (dot != base)))
            *dot = 0;
    } else {
        const char *b = strrchr(path, '/');
        snprintf_clip(base, sizeof base, "%s",
                      (path[0] ? (b ? (b + 1) : path) : "archive"));
        if (((strlen(base) <= 2) && (base[1] == ':')))
            snprintf(base, sizeof base, "archive");
    }
    snprintf(name_buf, sizeof name_buf, "%s%s", base, ext);
    name_len = (unsigned)strlen(name_buf);
    name_cur = (unsigned)strlen(base);
    arc_kind = kind;
    arc_method = method;
    ime_cancel();
    name_input = true;
    name_dir = false;
    name_ren = false;
    name_cmd = false;
    name_time = false;
    name_arc = true;
    dirty = true;
}
static void arc_create_run(void) {
    ime_cancel();
    name_input = false;
    name_arc = false;
    dirty = true;
    if ((((!name_len) || strchr(name_buf, '/')) || strchr(name_buf, '\\'))) {
        set_msg("compress: no name (or the name has / or \\)");
        return;
    }
    for (unsigned i = 0; (i < fl.lst.n); (i++))
        if (same_name(fl_name(i), name_buf)) {
            set_msg("compress: that name already exists");
            return;
        }
    unsigned nm = 0;
    for (unsigned i = 0; (i < fl.lst.n); (i++))
        if (is_marked(i))
            nm++;
    const int k = cursor_file();
    if (((!nm) && (k < 0)))
        return;
    const unsigned n = ((nm ? nm : 1u));
    if ((n > 32u)) {
        set_msg(
            "compress: 32 items at most (mark fewer, or put them in a folder)");
        return;
    }
    char (*pp)[264] = app_alloc_psram((n * 264u), 4, "compress paths");
    const char **pv =
        app_alloc_psram((n * sizeof(char *)), 4, "compress paths");
    if (((!pp) || (!pv))) {
        if (pp)
            app_free_psram(pp);
        if (pv)
            app_free_psram(pv);
        set_msg("compress: no memory");
        return;
    }
    unsigned o = 0;
    for (unsigned i = 0; ((i < fl.lst.n) && (o < n)); (i++))
        if ((nm ? is_marked(i) : (i == (unsigned)k))) {
            cwd_abs(fl_name(i), pp[o], 264);
            pv[o] = pp[o];
            o++;
        }
    char out[264 + 262];
    cwd_abs(name_buf, out, sizeof out);
    remember_cursor();
    release_bufs();
    want_list = true;
    const char *why = NULL;
    if ((!farc_create(out, arc_kind, arc_method, pv, o, (&why)))) {
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "compress: %s", (why ? why : "could not start"));
        set_msg(m);
    }
    app_free_psram(pp);
    app_free_psram(pv);
}
static void open_file(unsigned k) {
    const char *name = fl_name(k);
    const char *dot = strrchr(name, '.');
    char ext[5] = {0};
    if (dot)
        for (unsigned i = 0; ((i < 4) && dot[(1 + i)]); (i++))
            ext[i] = (char)(((dot[(1 + i)] >= 'a') && (dot[(1 + i)] <= 'z'))
                                ? (dot[(1 + i)] - 32)
                                : dot[(1 + i)]);
    char *full = PS->open_full;
    snprintf(full, sizeof PS->open_full, "%s%s%s", path, (path[0] ? "/" : ""),
             name);
    if (((!strcmp(ext, "VGM")) || (!strcmp(ext, "VGZ")))) {
        open_vgm(full, name, fl_ent(k)->size);
        return;
    }
#if SGNANO_RUBY
    if (open_by_type(name, fl_ent(k)->size))
        return; // 対応表が先（2026-11-06。組み込みの開き方より先に）
#endif
    if ((!strcmp(ext, "PNG"))) {
        open_png(full);
        return;
    }
    if (farc_is_archive(name)) {
        char a[264 + 262];
        cwd_abs(name, a, sizeof a);
        open_archive(a, false);
        return;
    } // 書庫の窓（2026-11-17）
    // .BIN は CD-ROM の生イメージ（2026-12-06）に使う。68K のフラット実行ファイルも .BIN に
    // なるが、ファイラーからは起動しない（2026-12-17 ユーザー指示）。ISO9660 の .BIN は
    // 17 セクタ（39984 B）以上必要なので、それ未満の .BIN はマウントを試さずに断る
    // （ファイラータスクの中で読み待ちをするとウォッチドッグで再起動するため）。
    if (((!strcmp(ext, "BIN")) && (fl_ent(k)->size < 40960u))) {
        set_msg("mount: ISO9660 PVD (CD001) not found");
        return;
    }
    if (vimg_is_image_ext(name)) { // FDD / CD-ROM イメージのマウント（2026-12-06）
        char a[264 + 262];
        char err[96];
        err[0] = 0;
        cwd_abs(name, a, sizeof a);
        const int slot = vimg_mount(a, 0u, err, sizeof err);
        if ((slot < 0)) {
            char m[TEXT_COLS + 1];
            snprintf_clip(m, sizeof m, "mount: %s",
                          (err[0] ? err : "could not mount"));
            set_msg(m);
            return;
        }
        scan_drives();
        vimg_status_t st;
        const bool is_cd = ((vimg_get((unsigned)slot, (&st)) && st.is_cd));
        const uint8_t want_kind = (is_cd ? DRV_VCD : DRV_VFD);
        const uint8_t want_idx =
            (is_cd ? (uint8_t)slot : (uint8_t)(USBFAT_VIMG_BASE + slot));
        for (unsigned i = 0u; (i < n_drives); (i++)) {
            if (((drives[i].kind == want_kind) &&
                 (drives[i].idx == want_idx))) {
                cur = (int)i;
                cur_drv = drives[cur];
                cur_auto = false;
                path[0] = 0;
                cursor = ((top = 0));
                list_valid = false;
                toc_n = 0;
                select_after[0] = 0;
                cur_ready = true;
                want_list = true;
                char m[TEXT_COLS + 1];
                snprintf_clip(m, sizeof m, "mounted %c: (%s)", drives[i].letter,
                              vimg_fmt_name(st.fmt));
                set_msg(m);
                break;
            }
        }
        dirty = true;
        return;
    }
    if ((((!strcmp(ext, "MID")) || (!strcmp(ext, "SMF"))) ||
         (!strcmp(
             ext,
             "SGT")))) { // SMF / SGT プレイヤー（2026-10-18、SGT は 2026-10-29）
        if (fl.busy) {
            set_msg("busy");
            return;
        }
        char nm[128]; // 一覧の置き場を返すので、名前と大きさを先に写す
        snprintf(nm, sizeof nm, "%s", name);
        const uint32_t sz = fl_ent(k)->size;
        release_bufs_for_open(); // 読み込みの環 32KB のため（2026-11-01: 一覧を持ったままだと取れず開かなかった）。閉じたら読み直す
        const char *why = NULL;
        if ((!fsmf_open(full, nm, sz, (&why)))) {
            reopen_list_after_failure();
            char m[TEXT_COLS + 1];
            snprintf(m, sizeof m, "SONG: %s", (why ? why : "could not open"));
            set_msg(m);
        } else
            smf_relist = true;
        dirty = true;
        return;
    }
#if SGNANO_RUBY
    if (((((!strcmp(ext, "RB")) || (!strcmp(ext, "MRB"))) ||
          (!strcmp(ext, "SGX"))) ||
         (!strcmp(ext, "COM"))) ||
         (((!strcmp(ext, "68K")) || (!strcmp(ext, "X"))) ||
          (!strcmp(ext, "OS9")))) {
        open_ruby(full, name, fl_ent(k)->size);
        return;
    }
    if (((!strcmp(ext, "BAS")) || (!strcmp(ext, "SGB")))) {
        open_ruby(full, name, fl_ent(k)->size);
        return;
    } // SG BASIC（ファームに組み込み、2026-10-31。rbrun.c が sgbasic へ渡す）   // SGX = 外部実行ファイル（2026-10-24、docs/sgx_abi.md）
    if ((!strcmp(ext, "CSH"))) {
        char a[264 + 262];
        cwd_abs(name, a, sizeof a);
        open_shell_script(a, name);
        return;
    } // シェルスクリプトを sgsh で（2026-12-17）
#endif
    if ((!strcmp(ext, "PY"))) {
        open_python_file(full, name, fl_ent(k)->size);
        return;
    } // MicroPython（2026-10-30）
    if ((((!strcmp(ext, "ODS")) || (!strcmp(ext, "FODS"))) ||
         (!strcmp(ext, "CSV")))) {
        open_sgcalc(full);
        return;
    } // SGCALC（2026-11-04）
#if SGNANO_RUBY
    if ((!strcmp(ext, "WAD"))) {
        open_doom(name);
        return;
    }
#endif
    char name_copy[256];
    snprintf(name_copy, sizeof name_copy, "%s", name);
    const uint32_t fsize = fl_ent(k)->size;
    release_bufs_for_open(); // テキスト（.txt）・それ以外はバイナリダンプ
    const char *why = NULL;
    if (ftext_open(full, name_copy, fsize, (strcmp(ext, "TXT") != 0), (&why))) {
        view = VIEW_TEXT;
        relist_after_view = true;
        return;
    }
    reopen_list_after_failure();
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "viewer: %s", (why ? why : "could not open"));
    set_msg(m);
}

// F9: カーソルのファイルをテキストとして、Shift+F9: 16 進で開く（拡張子によらない。2026-10-17）。Enter は .TXT 以外を 16 進で開く
static void open_text_key(bool dump) {
    const int k = cursor_file();
    if (((k < 0) || (fl_ent((unsigned)k)->attr & USBFAT_ATTR_DIR))) {
        set_msg((dump ? "バイナリビュアー: ファイルを選んでください"
                      : "テキストビュアー: ファイルを選んでください"));
        return;
    }
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    const char *name = fl_name((unsigned)k);
    char *full = PS->open_full;
    snprintf(full, sizeof PS->open_full, "%s%s%s", path, (path[0] ? "/" : ""),
             name);
    char name_copy[256];
    snprintf(name_copy, sizeof name_copy, "%s", name);
    const uint32_t fsize = fl_ent((unsigned)k)->size;
    release_bufs_for_open();
    const char *why = NULL;
    if (ftext_open(full, name_copy, fsize, dump, (&why))) {
        view = VIEW_TEXT;
        relist_after_view = true;
        return;
    }
    reopen_list_after_failure();
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "viewer: %s", (why ? why : "could not open"));
    set_msg(m);
}

// Shift+F12: 選んでいるドライブの素性を見せる（2026-10-09。2026-10-10 から、ATA は対応しそうな機器にだけ送る。fata.c）
static void identify_refused(const char *why) {
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "IDENTIFY: %s", why);
    set_msg(m);
    char l[TEXT_COLS + 16];
    snprintf(l, sizeof l, "[filer] %s", m); // 画面を見られないときのため
    fio_log(l);
}

static void open_identify(void) {
    if ((cur < 0)) {
        identify_refused("no drive");
        return;
    }
    if ((drives[cur].kind == DRV_FDD)) {
        identify_refused(
            "not for the floppy drive (UFI has no ATA pass-through)");
        return;
    }
    if ((drives[cur].kind == DRV_SYS)) {
        identify_refused(
            "S: is the built-in flash (4 MB from 0x00800000, FAT12)");
        return;
    }
    if (((drives[cur].kind == DRV_CD) && (view == VIEW_CDPLAY))) {
        identify_refused("stop the CD first");
        return;
    }
    // 【2026-10-10】光学ドライブには ATA PASS-THROUGH を送らない（GT50N が固まった）。MMC の標準のコマンドで素性を読む（fata.c）
    if ((fl.busy || fload_active())) {
        identify_refused("the drive is busy");
        return;
    }
    char title[64], d[56];
    drive_desc((&drives[cur]), d, sizeof d);
    snprintf(title, sizeof title, "%c: %s", drive_letter((unsigned)cur), d);
    const char *why = NULL;
    if ((!fata_open((drives[cur].kind == DRV_CD), drives[cur].idx, title,
                    (&why)))) {
        identify_refused((why ? why : "could not start"));
        return;
    }
    char l[96];
    snprintf(l, sizeof l, "[filer] drive info on %s", title);
    fio_log(l);
    show_help = false;
    drive_menu = false;
    view = VIEW_ATA;
}

// ---- 書けるドライブ（2026-10-09）: FAT（USB ストレージ・フロッピー）と exFAT。NTFS・CD は読むだけ ----
static int dst_kind(const drive_t *d) {
    if ((!d->ready))
        return -1;
    if ((d->kind == DRV_FDD))
        return FCOPY_DST_FDD;
    if ((d->kind == DRV_SYS))
        return FCOPY_DST_FAT; // S:（idx = USBFAT_SYS、区画の先頭 0）
    if ((d->kind == DRV_VFD)) {
        vimg_status_t st;
        if ((vimg_get((unsigned)(d->idx - USBFAT_VIMG_BASE), (&st)) &&
             (!st.read_only))) {
            return FCOPY_DST_FAT;
        }
        return -1;
    }
    if ((d->kind != DRV_MSC))
        return -1;
    if (usbpart_is_fat(d->pfs))
        return FCOPY_DST_FAT;
    if (((d->pfs == PFS_EXFAT) || (d->pfs == PFS_NTFS)))
        return FCOPY_DST_FS; // NTFS も（2026-10-09）
    return -1;
}
static bool cur_is_fs(void) {
    return (
        (((cur >= 0) && (drives[cur].kind == DRV_MSC)) &&
         ((drives[cur].pfs == PFS_EXFAT) || (drives[cur].pfs == PFS_NTFS))));
}

// ---- ファイルの新規作成（2026-10-09）: N で名前を打ち、Enter で 0 バイトのファイルを作る ----
static bool can_write_here(void) {
    if (((((cur < 0) || (!list_valid)) || cd_tracks()) ||
         (drives[cur].kind == DRV_CD)))
        return false;
    if (cur_is_fs())
        return fs_writable(fs_vol(0));
    return (((drives[cur].kind == DRV_FDD) || usbpart_is_fat(drives[cur].pfs)));
}

static void start_name(bool dir) {
    const char *what = ((dir ? "new folder" : "new file"));
    char m[TEXT_COLS + 1];
    if ((!can_write_here())) {
        snprintf(m, sizeof m, "%s: only on a FAT / exFAT / NTFS drive", what);
        set_msg(m);
        return;
    }
    if (((fio_wr_busy || fl.busy) || fload_active())) {
        snprintf(m, sizeof m, "%s: the drive is busy", what);
        set_msg(m);
        return;
    }
    ime_cancel();
    name_input = true;
    name_dir = dir;
    name_ren = false;
    name_cmd = false;
    name_time = false;
    name_arc = false;
    name_len = 0;
    name_cur = 0;
    name_buf[0] = 0;
    dirty = true;
}
static void start_new_file(void) {
    start_name(false);
}
static void start_new_dir(void) {
    start_name(true);
} // フォルダを作る（K、2026-10-18。PC-98 の FD と同じキー）

static int cursor_file(void);
// 名前の変更（W、2026-10-23）: 名前の欄に今の名前を出し、直して Enter。同じフォルダの中だけ（usbfat_rename / fs_rename は名前だけを取る）
static void start_rename(void) {
    const int k = cursor_file();
    if ((k < 0))
        return;
    if ((!can_write_here())) {
        set_msg("rename: only on a FAT / exFAT / NTFS drive");
        return;
    }
    if (((fio_wr_busy || fl.busy) || fload_active())) {
        set_msg("rename: the drive is busy");
        return;
    }
    op_k = (unsigned)k;
    snprintf(name_buf, sizeof name_buf, "%s", fl_name((unsigned)k));
    name_len = (unsigned)strlen(name_buf);
    // カーソルは拡張子の前に（ファイル。2026-11-16: 拡張子を残して名前の末尾に足せるように）。フォルダ・拡張子の無い名前は終わり
    {
        const char *dot = strrchr(name_buf, '.');
        const bool is_dir =
            (((fl_ent((unsigned)k)->attr & USBFAT_ATTR_DIR) != 0));
        name_cur = (((((!is_dir) && dot) && (dot != name_buf))
                         ? (unsigned)(dot - name_buf)
                         : name_len));
    }
    ime_cancel();
    name_input = true;
    name_dir = false;
    name_ren = true;
    name_cmd = false;
    name_time = false;
    name_arc = false;
    dirty = true;
}

static bool same_name(
    const char *a,
    const char *
        b) { // 大文字小文字を区別しない（ASCII だけ。FAT・exFAT・NTFS とも区別しない）
    while ((((*a) && (*b)) &&
            ((((*a) | 0x20) == ((*b) | 0x20)) || ((*a) == (*b))))) {
        a++;
        b++;
    }
    return (((!(*a)) && (!(*b))));
}

static void rename_file(void) {
    ime_cancel();
    name_input = false;
    name_ren = false;
    dirty = true;
    const char *old = fl_name(op_k);
    if ((((!name_len) || (!strcmp(name_buf, "."))) ||
         (!strcmp(name_buf, "..")))) {
        set_msg("rename: no name");
        return;
    }
    if ((strchr(name_buf, '/') || strchr(name_buf, '\\'))) {
        set_msg(
            "rename: the name cannot have / or \\ (only inside this folder)");
        return;
    }
    if ((!strcmp(name_buf, old))) {
        set_msg("rename: the name is the same");
        return;
    }
    for (unsigned i = 0; (i < fl.lst.n);
         (i++)) // ほかの項目と同じ名前は断る（大文字小文字だけ変えるのはよい）
        if (((i != op_k) && same_name(fl_name(i), name_buf))) {
            set_msg("rename: that name already exists");
            return;
        }
    if ((fl_ent(op_k)->attr & USBFAT_ATTR_RO)) {
        set_msg("rename: the item is read-only (A to change)");
        return;
    }
    char full[sizeof path + 262];
    snprintf(full, sizeof full, "%s%s%s", path, (path[0] ? "/" : ""), old);
    select_drive_for_io();
    fb_was_visible = vga_fb_visible();
    vga_set_fb_visible(false); // 書いている間は FB を隠す
    fio_wr_done = false;
    fio_wr_busy = true;
    wr_what = "renamed to";
    const bool started =
        ((cur_is_fs() ? fs_rename(fs_vol(0), full, name_buf, fio_write_done)
                      : usbfat_rename(full, name_buf, fio_write_done)));
    if ((!started)) {
        fio_wr_busy = false;
        if (fb_was_visible)
            vga_set_fb_visible(true);
        if (usbfat_refused) {
            char m[TEXT_COLS + 1];
            snprintf(m, sizeof m, "rename: %s", usbfat_refused);
            usbfat_refused = NULL;
            set_msg(m);
        } else
            set_msg("rename: could not start (bad name or the drive is busy)");
        return;
    }
    set_msg("renaming...");
    char l[sizeof full + sizeof name_buf + 24];
    snprintf(l, sizeof l, "[filer] rename: %s -> %s", full, name_buf);
    fio_log(l);
}

static void create_file(void) {
    ime_cancel();
    name_input = false;
    dirty = true;
    const char *what = ((name_dir ? "new folder" : "new file"));
    char m[TEXT_COLS + 1];
    if ((((!name_len) || (!strcmp(name_buf, "."))) ||
         (!strcmp(name_buf, "..")))) {
        snprintf(m, sizeof m, "%s: no name", what);
        set_msg(m);
        return;
    }
    for (
        unsigned i = 0; (i < fl.lst.n);
        (i++)) { // 同じ名前があれば断る（usbfat_write_file は中身を置き換えるので）
        const char *a = fl_name(i), *b = name_buf;
        while ((((*a) && (*b)) &&
                ((((*a) | 0x20) == ((*b) | 0x20)) || ((*a) == (*b))))) {
            a++;
            b++;
        }
        if (((!(*a)) && (!(*b)))) {
            snprintf(m, sizeof m, "%s: that name already exists", what);
            set_msg(m);
            return;
        }
    }
    char full[sizeof path + sizeof name_buf + 2];
    snprintf(full, sizeof full, "%s%s%s", path, (path[0] ? "/" : ""), name_buf);
    if ((name_dir && usbfat_dir_too_deep(full))) {
        snprintf(m, sizeof m, "%s: the path is too long", what);
        set_msg(m);
        return;
    }
    select_drive_for_io();
    fb_was_visible = vga_fb_visible();
    vga_set_fb_visible(
        false); // 書いている間は FB を隠す（PSRAM の取り出しとフラッシュのコードが取り合わない）
    static const uint8_t none[1];
    fio_wr_done = false;
    fio_wr_busy = true;
    wr_what = "created";
    const bool started =
        ((name_dir ? (cur_is_fs() ? fs_mkdir(fs_vol(0), full, fio_write_done)
                                  : usbfat_mkdir(full, fio_write_done))
                   : (cur_is_fs()
                          ? fs_write(fs_vol(0), full, 0, NULL, fio_write_done)
                          : usbfat_write_file(full, none, 0, fio_write_done))));
    if ((!started)) {
        fio_wr_busy = false;
        if (fb_was_visible)
            vga_set_fb_visible(true);
        snprintf(m, sizeof m,
                 "%s: could not start (bad name or the drive is busy)", what);
        set_msg(m);
        return;
    }
    set_msg((name_dir ? "creating the folder..." : "creating the file..."));
    char l[sizeof full + 24];
    snprintf(l, sizeof l, "[filer] %s: %s", what, full);
    fio_log(l);
}

// 名前の欄のキー。IME があれば先に渡し、印字できる ASCII を足し、BS で消し（UTF-8 は 1 文字ずつ）、Enter で作る・写す、ESC でやめる
// カーソルの位置に入れる（2026-11-16。以前は終わりに足すだけだった）
static void name_add(const char *s) {
    const size_t n = strlen(s);
    if ((name_cur > name_len))
        name_cur = name_len;
    if (((name_len + n) >= sizeof name_buf))
        return;
    memmove(((name_buf + name_cur) + n), (name_buf + name_cur),
            ((name_len - name_cur) + 1u));
    memcpy((name_buf + name_cur), s, n);
    name_len += (unsigned)n;
    name_cur += (unsigned)n;
}
static unsigned name_prev(unsigned i) {
    if ((!i))
        return 0;
    i--;
    while ((i && (((uint8_t)name_buf[i] & 0xC0u) == 0x80u)))
        i--;
    return i;
} // 1 字前
static unsigned name_next(unsigned i) {
    if ((i >= name_len))
        return name_len;
    i++;
    while (((i < name_len) && (((uint8_t)name_buf[i] & 0xC0u) == 0x80u)))
        i++;
    return i;
}
static void name_cut(unsigned a, unsigned b) {
    memmove((name_buf + a), (name_buf + b), ((name_len - b) + 1u));
    name_len -= ((b - a));
    name_cur = a;
}
static bool name_key(int key) {
    if (((key == KEY_IME) ||
         (key == KEY_F(12)))) { // 名前の欄でも IME のオン・オフ（2026-11-03）
        if ((ime_mode() == IME_OFF))
            ime_set_mode(IME_HIRA);
        else {
            char c[200];
            ime_flush(c, sizeof c);
            if (c[0])
                name_add(c);
            ime_set_mode(IME_OFF);
        }
        dirty = true;
        return true;
    }
    if ((ime_mode() != IME_OFF)) {
        if (imecand_key(key)) {
            dirty = true;
            return true;
        } // 候補の窓が先に見る（2026-11-15）
        char c[200];
        const bool used = ime_key(key, c, sizeof c);
        if (c[0])
            name_add(c);
        if ((used || c[0])) {
            dirty = true;
            return true;
        } // 確定した Enter はここで止める（次に押すと作る）
    }
    if ((key == KEY_ESC)) {
        name_input = false;
        name_ren = false;
        name_cmd = false;
        name_time = false;
        name_arc = false;
        ime_cancel();
        dirty = true;
        return true;
    }
    if ((key == KEY_ENTER)) {
        if (name_time)
            time_set_enter();
        else if (name_arc)
            arc_create_run();
        else if (name_cmd)
            ctx_cmd_run();
        else if (name_ren)
            rename_file();
        else
            create_file();
        return true;
    }
    if ((name_cur > name_len))
        name_cur = name_len;
    if ((key == KEY_LEFT)) {
        name_cur = name_prev(name_cur);
        dirty = true;
        return true;
    } // カーソルを動かす（2026-11-16）
    if ((key == KEY_RIGHT)) {
        name_cur = name_next(name_cur);
        dirty = true;
        return true;
    }
    if ((key == KEY_HOME)) {
        name_cur = 0;
        dirty = true;
        return true;
    }
    if ((key == KEY_END)) {
        name_cur = name_len;
        dirty = true;
        return true;
    }
    if ((key == KEY_BS)) {
        if (name_cur)
            name_cut(name_prev(name_cur), name_cur);
        dirty = true;
        return true;
    } // カーソルの前の 1 字
    if ((key == KEY_DEL)) {
        if ((name_cur < name_len))
            name_cut(name_cur, name_next(name_cur));
        dirty = true;
        return true;
    } // カーソルの所の 1 字
    if (((key >= 0x20) && (key < 0x7F))) {
        const char t[2] = {(char)key, 0};
        name_add(t);
        dirty = true;
    }
    return true; // 打っている間はほかのキーを効かせない
}

// 書き込みが終わった: FB を戻し、知らせて、一覧を読み直す（カーソルは作ったファイルへ）
static void write_finished(void) {
    fio_wr_done = false;
    if (fb_was_visible)
        vga_set_fb_visible(true);
    char m[TEXT_COLS + 1];
    if (fio_wr_ok)
        snprintf(m, sizeof m, "%s %.60s", wr_what, name_buf);
    else
        snprintf(m, sizeof m, "could not %s %.20s: %.36s",
                 ((wr_what[0] == 'd')
                      ? "delete"
                      : ((wr_what[0] == 'a')
                             ? "change"
                             : ((wr_what[0] == 'r') ? "rename to" : "create"))),
                 name_buf, (fio_wr_why ? fio_wr_why : "?"));
    set_msg(m);
    char l[TEXT_COLS + 24];
    snprintf(l, sizeof l, "[filer] %s", m);
    fio_log(l);
    if ((fio_wr_ok && (wr_what[0] != 'd'))) {
        snprintf(select_after, sizeof select_after, "%.120s", name_buf);
        select_idx = cursor;
    } else {
        select_idx = cursor;
        snprintf(select_after, sizeof select_after, "%.120s", name_buf);
    } // 消した: 名前は見つからないので同じ番号へ（末尾なら最後へ）
    want_list = true;
}

// ---- FB を 0 で消す（Shift+F2）・全画素の輝度を 1/2 にする（Shift+F3）（2026-10-09）----
// 表示ページに対して。PSRAM へ書くのはアプリ時間だけなので、残り時間を見ながら少しずつ（数フレームから数十フレーム）進める。
// 1/2 は RGB555 のときだけ（ピン順の形式でも各色は続いたビットなので、1 ビット右へずらして各色の最上位を落とせばよい）
#define FBOP_BYTES ((uint32_t)VGA_H_ACTIVE * VGA_V_ACTIVE * 2u)
#define FBOP_CHUNK 2048u
static uint8_t fbop; // 0 = なし、1 = 0 で消す、2 = 輝度を 1/2
static uint32_t fbop_off;
static void fbop_start(int op) {
    if (fbop) {
        set_msg("FB: still working");
        return;
    }
    if (fpng_active()) {
        set_msg("FB: an image is loading");
        return;
    }
    if ((!app_fb_page(app_fb_disp()))) {
        set_msg("FB: no framebuffer");
        return;
    }
    if (((op == 2) && (vga_get_mode() != VGA_MODE_RGB555))) {
        set_msg("FB: half brightness works only in RGB555");
        return;
    }
    fbop = (uint8_t)op;
    fbop_off = 0;
    // 始めた・終わったの知らせは出さない（2026-10-25 ユーザー指示: FB の消去で窓を出さない。明るさを半分にするのも同じ）。ログには残す
}
static void fbop_step(void) {
    if ((!fbop))
        return;
    uint8_t *const page = (uint8_t *)app_fb_page(app_fb_disp());
    if ((!page)) {
        fbop = 0;
        return;
    }
    while (((fbop_off < FBOP_BYTES) && (video_app_us_left() >= 300u))) {
        const uint32_t n =
            ((((FBOP_BYTES - fbop_off) < FBOP_CHUNK) ? (FBOP_BYTES - fbop_off)
                                                     : FBOP_CHUNK));
        uint32_t *w = (uint32_t *)(void *)(page + fbop_off);
        if ((fbop == 1))
            memset(w, 0, n);
        else
            for (uint32_t i = 0; (i < (n / 4u)); (i++))
                w[i] = (((w[i] >> 1) & 0x3DEF3DEFu)); // 2 画素ずつ: 各色を 1/2
        fbop_off += n;
    }
    if ((fbop_off < FBOP_BYTES))
        return;
    char m[64];
    snprintf(m, sizeof m, "FB page %u: %s", app_fb_disp(),
             ((fbop == 1) ? "cleared" : "brightness halved"));
    char l[80];
    snprintf(l, sizeof l, "[filer] %s", m);
    fio_log(l);
    fbop = 0;
}

// ---- 消す（2026-10-09）: Del で確かめ、y で消す。2026-11-09 から印・範囲の複数と、フォルダの中身ごと（fdel.c）----
static int
cursor_file(void) { // カーソルの項目（fl の番号）。".." やトラックなら -1
    if ((((cur < 0) || (!list_valid)) || cd_tracks()))
        return -1;
    if (((!in_root()) && (cursor == 0)))
        return -1;
    const unsigned k = ((cursor - (in_root() ? 0u : 1u)));
    return (((k < fl.lst.n) ? (int)k : -1));
}

// Alt+F8: カーソルの VGM/VGZ を 96kHz/24bit WAV に書き出す（2026-11-09、ユーザー指示）。
// 出力は同じフォルダの同じ名前 + .wav。A:/G: など、いま開いているドライブに書く（S: は容量が少ないことがある）。
static void render_wav_key(void) {
    const int k = cursor_file();
    if (((k < 0) || (fl_ent((unsigned)k)->attr & USBFAT_ATTR_DIR))) {
        set_msg("render: choose a .vgm or .vgz file");
        return;
    }
    const char *name = fl_name((unsigned)k);
    const char *ext = strrchr(name, '.');
    if (((!ext) || ((!name_ieq(ext, ".vgm")) && (!name_ieq(ext, ".vgz"))))) {
        set_msg("render: choose a .vgm or .vgz file");
        return;
    }
    if ((!can_write_here())) {
        set_msg("render: this drive cannot be written");
        return;
    }
    if ((((((fl.busy || fio_wr_busy) || fsplit_active()) || fcopy_active()) ||
          fjob_active()) ||
         fzm_active())) {
        set_msg("render: the drive is busy");
        return;
    }
    char cwd[264], in[264 + 262], out[264 + 262];
    filer_cwd(cwd, sizeof cwd);
    snprintf(in, sizeof in, "%s%s%s", cwd,
             ((cwd[0] && (cwd[(strlen(cwd) - 1u)] == '/')) ? "" : "/"), name);
    snprintf(out, sizeof out, "%s", in);
    const char *slash = strrchr(out, '/');
    char *dot = strrchr(out, '.');
    if ((dot && ((!slash) || (dot > slash))))
        snprintf(dot, (size_t)((out + sizeof out) - dot), ".wav");
    else
        snprintf((out + strlen(out)), (sizeof out - strlen(out)), ".wav");
    remember_cursor();
    release_bufs(); // 一覧の SRAM を返して、読み書きの受け場を空ける（終われば読み直す）
    want_list = true;
    const char *why = NULL;
    if ((!frender_start(in, out, (&why)))) {
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "render: %s", (why ? why : "could not start"));
        set_msg(m);
        dirty = true;
        return;
    }
    fio_log("[filer] render started (Alt+F8)");
    dirty = true;
}

// コピー・移動の下回り（下で定義）。削除も同じ口を使う
static void src_select(void);
static bool src_list(const char *p, usbfat_list_t *o,
                     usbfat_write_done_fn done);
static bool src_del(const char *p, usbfat_write_done_fn done);
static bool
job_pick(unsigned i); // 印・範囲・カーソルのどれで選んだか（下で定義）
static const fdel_ops_t fdel_ops = {src_select, src_list, src_del};

// 消す項目を数える（".." と CD のトラックは選べない）
static unsigned delete_selected(bool *has_dir) {
    const unsigned off = ((in_root() ? 0u : 1u)), vn = view_count();
    unsigned n = 0;
    if (has_dir)
        *has_dir = false;
    for (unsigned i = off; ((i < vn) && ((i - off) < fl.lst.n)); (i++)) {
        if ((!job_pick(i)))
            continue;
        n++;
        if ((has_dir && (fl_ent((i - off))->attr & USBFAT_ATTR_DIR)))
            *has_dir = true;
    }
    return n;
}

static void ask_delete(void) {
    if ((((cur < 0) || cd_tracks()) || (!list_valid))) {
        set_msg("delete: choose files or folders");
        return;
    }
    if ((!can_write_here())) {
        set_msg("delete: only on a FAT / exFAT / NTFS drive");
        return;
    }
    if ((((fio_wr_busy || fl.busy) || fload_active()) || fdel_active())) {
        set_msg("delete: the drive is busy");
        return;
    }
    const unsigned n = delete_selected((&del_has_dir));
    if ((!n)) {
        set_msg("delete: nothing chosen (not \"..\")");
        return;
    }
    if (((drives[cur].kind == DRV_SYS) &&
         in_root())) { // S: のシステムのフォルダは消せない（先に断る）
        const unsigned off = 0u, vn = view_count();
        for (unsigned i = off; ((i < vn) && (i < fl.lst.n)); (i++))
            if ((job_pick(i) && sysdisk_protected(fl_name(i)))) {
                set_msg("delete: a system folder cannot be deleted");
                return;
            }
    }
    del_count = n;
    // 最初に選んだ項目の名前を控える（1 つのときの窓と、終わったあとのカーソル用）
    const unsigned off = ((in_root() ? 0u : 1u)), vn = view_count();
    name_buf[0] = 0;
    op_k = 0;
    for (unsigned i = off; ((i < vn) && ((i - off) < fl.lst.n)); (i++)) {
        if ((!job_pick(i)))
            continue;
        snprintf(name_buf, sizeof name_buf, "%s", fl_name((i - off)));
        op_k = ((i - off));
        break;
    }
    del_confirm = true;
    del_sel = 1; // 確かめの窓（開いたときは「いいえ」）
    msg[0] = 0;
    dirty = true;
}

static void do_delete(void) {
    const unsigned n = delete_selected(NULL);
    if ((!n)) {
        set_msg("delete: nothing chosen");
        return;
    }
    fdel_item_t *items =
        app_alloc_psram((n * sizeof *items), 4, "delete items");
    if ((!items)) {
        set_msg("delete: no memory");
        want_list = true;
        return;
    }
    const unsigned off = ((in_root() ? 0u : 1u)), vn = view_count();
    unsigned k = 0;
    for (unsigned i = off; (((i < vn) && ((i - off) < fl.lst.n)) && (k < n));
         (i++)) {
        if ((!job_pick(i)))
            continue;
        items[k].name = fl_name((i - off));
        items[k].is_dir = (((fl_ent((i - off))->attr & USBFAT_ATTR_DIR) != 0));
        k++;
    }
    const char *why = NULL;
    const bool started = fdel_start((&fdel_ops), path, items, n, (&why));
    app_free_psram(items); // fdel_start が名前を写した
    if ((!started)) {
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "delete: %s", (why ? why : "could not start"));
        set_msg(m);
        want_list = true;
        dirty = true;
        return;
    }
    fio_wr_busy = true; // 削除の間は一覧・コピー・区画の走査を止める
    fb_was_visible = vga_fb_visible();
    vga_set_fb_visible(false);
    remember_cursor();
    release_bufs(); // 一覧の SRAM を返す（フォルダを読む受け場と、usbfat の名前の作業場のため）
    set_msg("deleting...");
    char l[160];
    snprintf_clip(l, sizeof l, "[filer] delete: %u item(s) in %c:/%s", n,
                  drive_letter((unsigned)cur), path);
    fio_log(l);
    dirty = true;
}

// ---- 属性を変える（A、2026-10-16）: 窓で印を選び、Enter で書く。FAT・exFAT・NTFS ----
static void ask_attr(void) {
    const int k = cursor_file();
    if ((k < 0))
        return;
    if ((!can_write_here())) {
        set_msg("attributes: only on a FAT / exFAT / NTFS drive");
        return;
    }
    if (((fio_wr_busy || fl.busy) || fload_active())) {
        set_msg("attributes: the drive is busy");
        return;
    }
    op_k = (unsigned)k;
    snprintf(name_buf, sizeof name_buf, "%s", fl_name((unsigned)k));
    attr_bits = ((fl_ent((unsigned)k)->attr & USBFAT_ATTR_CHANGE));
    attr_sel = 0;
    attr_menu = true;
    show_help = false;
    drive_menu = false;
    char l[TEXT_COLS + 24];
    snprintf(l, sizeof l, "[filer] attributes: %.60s (now %02x)", name_buf,
             attr_bits);
    fio_log(l);
    dirty = true;
}

static void do_set_attr(void) {
    char p[sizeof path + 260];
    snprintf(p, sizeof p, "%s%s%s", path, (path[0] ? "/" : ""), fl_name(op_k));
    select_drive_for_io();
    fb_was_visible = vga_fb_visible();
    vga_set_fb_visible(false);
    fio_wr_done = false;
    fio_wr_busy = true;
    wr_what = "attributes set:";
    const bool started =
        ((cur_is_fs() ? fs_set_attr(fs_vol(0), p, attr_bits, fio_write_done)
                      : usbfat_set_attr(p, attr_bits, fio_write_done)));
    if ((!started)) {
        fio_wr_busy = false;
        if (fb_was_visible)
            vga_set_fb_visible(true);
        set_msg("attributes: could not start (the drive is busy)");
        return;
    }
    set_msg("writing the attributes...");
    char l[sizeof p + 40];
    snprintf(l, sizeof l, "[filer] attributes: %s -> %02x", p, attr_bits);
    fio_log(l);
}

static void attr_key(int key) {
    const int up = ((((key >= 'a') && (key <= 'z')) ? (key - 32) : key));
    if ((key == KEY_UP))
        attr_sel = (uint8_t)((attr_sel + 3u) % 4u);
    else if (((key == KEY_DOWN) || (key == KEY_TAB)))
        attr_sel = (uint8_t)((attr_sel + 1u) % 4u);
    else if ((key == ' '))
        attr_bits ^= attr_rows[attr_sel].bit;
    else if ((key == KEY_ESC)) {
        attr_menu = false;
        dirty = true;
        // やめたら知らせは出さずに戻る（2026-10-24）
    } else if ((key == KEY_ENTER)) {
        attr_menu = false;
        do_set_attr();
    } else
        for (unsigned i = 0; (i < 4u); (i++))
            if ((up == attr_rows[i].key)) {
                attr_bits ^= attr_rows[i].bit;
                attr_sel = (uint8_t)i;
            }
    dirty = true;
}

// ---- コピー・移動（2026-10-18 に作り直し。ftree.c・fjob.c）----
// C でコピー、V で移動。範囲を選んでいればその範囲を、選んでいなければカーソルの項目を。フォルダは中身ごと。
// 行き先はドライブとフォルダの木から選ぶ（左右でドライブ、上下でフォルダ、Enter で決める）
static bool cur_fsv(void) {
    return (((drives[cur].kind == DRV_MSC) && ((drives[cur].pfs == PFS_EXFAT) ||
                                               (drives[cur].pfs == PFS_NTFS))));
}
static void src_select(void) {
    select_drive_for_io();
}
static bool src_list(const char *p, usbfat_list_t *o,
                     usbfat_write_done_fn done) {
    if (((drives[cur].kind == DRV_CD) || (drives[cur].kind == DRV_VCD)))
        return isofs_list(p, o, done);
    if (cur_fsv())
        return fs_list(fs_vol(0), p, o, done);
    return usbfat_list(
        p, o, done); // 向き先は src_select（select_drive_for_io）が決めた
}
static bool src_del(const char *p, usbfat_write_done_fn done) {
    return (
        (cur_fsv() ? fs_delete(fs_vol(0), p, done) : usbfat_delete(p, done)));
}

// コピー・移動で処理するか（表示の番号 i）: 印（Space）があれば印の付いたもの、無ければ Shift で選んだ範囲、それも無ければカーソルの項目（2026-10-24）
static bool job_pick(unsigned i) {
    const unsigned off = ((in_root() ? 0u : 1u));
    if ((i < off))
        return false; // ".."
    if (n_marks)
        return is_marked((i - off));
    if (sel_active())
        return in_sel(i);
    return ((i == cursor));
}
static void ask_copy_move(bool move) {
    const char *what = ((move ? "move" : "copy"));
    char m[TEXT_COLS + 1];
    if ((((cur < 0) || cd_tracks()) || (!list_valid))) {
        snprintf(m, sizeof m, "%s: choose files or folders", what);
        set_msg(m);
        return;
    }
    if ((view == VIEW_CDPLAY)) {
        snprintf(m, sizeof m, "%s: stop the CD first", what);
        set_msg(m);
        return;
    }
    if (((((fio_wr_busy || fl.busy) || fload_active()) || fsrc_busy()) ||
         fcopy_active())) {
        snprintf(m, sizeof m, "%s: the drive is busy", what);
        set_msg(m);
        return;
    }
    if ((move && ((drives[cur].kind == DRV_CD) ||
                  (drives[cur].kind == DRV_VCD)))) {
        set_msg("move: the CD cannot be changed (copy instead)");
        return;
    }
    if (((move && (drives[cur].kind == DRV_SYS)) &&
         in_root())) // S: のシステムのフォルダは動かせない（写してから消すので、先に断る。2026-10-24）
        for (unsigned i = 0; ((i < view_count()) && (i < fl.lst.n)); (i++))
            if ((job_pick(i) && sysdisk_protected(fl_name(i)))) {
                set_msg("move: a system folder cannot be moved");
                return;
            }
    const bool any = ((
        (n_marks || sel_active()) ? true : (!((!in_root()) && (cursor == 0)))));
    if ((!any)) {
        snprintf(m, sizeof m, "%s: choose files or folders (not \"..\")", what);
        set_msg(m);
        return;
    }
    ftree_drive_t dv[FTREE_DRIVES];
    unsigned nd = 0, first = 0;
    for (unsigned i = 0; ((i < n_drives) && (nd < FTREE_DRIVES)); (i++)) {
        const int k = dst_kind((&drives[i]));
        if ((k < 0))
            continue;
        if (((int)i == cur))
            first = nd;
        dv[nd] = (ftree_drive_t){
            drive_letter(i), (uint8_t)k, drives[i].idx,
            (uint8_t)((drives[i].pfs == PFS_NTFS) ? FSV_NTFS : FSV_EXFAT),
            drives[i].plba};
        pick_map[(nd++)] = (uint8_t)i;
    }
    if ((!nd)) {
        snprintf(m, sizeof m,
                 "%s: no drive can be written (FAT / exFAT / NTFS only)", what);
        set_msg(m);
        return;
    }
    // ツリーを開く前に、コピー元の項目を PSRAM に控える（開いたあと本体一覧を返すため。2026-10-29）
    const unsigned off = ((in_root() ? 0u : 1u)), vn = view_count();
    unsigned cnt = 0;
    size_t names = 0;
    for (unsigned i = off; (i < vn); (i++))
        if (job_pick(i)) {
            cnt++;
            names += ((strlen(fl_name((i - off))) + 1u));
        }
    if ((!cnt)) {
        snprintf(m, sizeof m, "%s: nothing chosen", what);
        set_msg(m);
        return;
    }
    fjob_item_t *items =
        app_alloc_psram((cnt * sizeof *items), 4, "copy items");
    char *pool = app_alloc_psram((names ? names : 1u), 4, "copy item names");
    if (((!items) || (!pool))) {
        if (items)
            app_free_psram(items);
        if (pool)
            app_free_psram(pool);
        snprintf(m, sizeof m, "%s: no memory", what);
        set_msg(m);
        return;
    }
    unsigned k = 0;
    char *pp = pool;
    for (unsigned i = off; ((i < vn) && (k < cnt)); (i++)) {
        if ((!job_pick(i)))
            continue;
        const unsigned e = ((i - off));
        const char *nm = fl_name(e);
        const size_t l = strlen(nm);
        memcpy(pp, nm, (l + 1u));
        items[(k++)] = (fjob_item_t){pp, fl_ent(e)->size, fl_ent(e)->attr,
                                     fl_ent(e)->mtime, fl_ent(e)->ctime};
        pp += ((l + 1u));
    }
    job_items = items;
    job_pool = pool;
    job_n = cnt;
    job_pending = true;
    filer_leave(); // ツリーを開く前に一覧と下書きを返す（SRAM を空ける。2026-10-29）
    if ((!cur_fsv())) { // 読み出し元が FAT なら、前の exFAT・NTFS のボリュームを閉じる（2026-11-09）
        fsvol_t *old = fs_vol(0);
        if ((old && (!fs_busy(old)))) {
            fs_close(old);
            fsrc_use_fs(NULL);
        }
    }
    if ((!ftree_open(dv, nd, first, (move ? "移動先" : "コピー先")))) {
        job_items = NULL;
        job_pool = NULL;
        job_n = 0;
        job_pending = false;
        app_free_psram(pool);
        app_free_psram(items);
        want_list = true; // 一覧を返したので読み直す
        snprintf(m, sizeof m, "%s: no memory", what);
        set_msg(m);
        return;
    }
    pick_move = move;
    snprintf(m, sizeof m, "[filer] %s: choose the destination folder", what);
    fio_log(m);
    dirty = true;
}

// 行き先を決めた: 選んだ項目を並べてまとめてのコピー・移動を始める
static void start_job(int pick, const char *dst_dir) {
    fjob_item_t *items = job_items;
    char *pool = job_pool;
    const unsigned n = job_n;
    const bool pending = job_pending;
    job_items = NULL;
    job_pool = NULL;
    job_n = 0;
    job_pending = false;
    if ((!pending)) {
        dirty = true;
        return;
    } // 念のため
    if ((pick <
         0)) { // 行き先を選ぶのをやめた: 知らせは出さずに戻る（2026-10-24）
        app_free_psram(pool);
        app_free_psram(items);
        want_list = true;
        dirty = true;
        return; // ツリーを開く前に一覧を返しているので読み直す
    }
    const unsigned d = pick_map[pick];
    if (((d >= n_drives) || (cur < 0))) {
        app_free_psram(pool);
        app_free_psram(items);
        want_list = true;
        set_msg("copy: the drive is gone");
        return;
    }
    if (((drives[d].kind == DRV_SYS) &&
         sysdisk_protected(
             dst_dir))) { // S: のシステムのフォルダへは書かせない（2026-10-29）
        app_free_psram(pool);
        app_free_psram(items);
        want_list = true;
        set_msg((pick_move ? "move: the destination is a system folder"
                           : "copy: the destination is a system folder"));
        return;
    }
    const fjob_src_t src = {
        drive_letter(cur),
        ((((drives[cur].kind == DRV_CD) || (drives[cur].kind == DRV_VCD))
              ? FCOPY_SRC_ISO
              : (cur_fsv() ? FCOPY_SRC_FS : FCOPY_SRC_FAT))),
        src_select, src_list,
        ((((drives[cur].kind == DRV_CD) || (drives[cur].kind == DRV_VCD))
              ? NULL
              : src_del))};
    const ftree_drive_t dst = {
        drive_letter(d), (uint8_t)dst_kind((&drives[d])), drives[d].idx,
        (uint8_t)((drives[d].pfs == PFS_NTFS) ? FSV_NTFS : FSV_EXFAT),
        drives[d].plba};
    const char *why = NULL;
    // 木を開いている間にファイラーが取り直した下書きの置き場（14KB）を返してから始める（2026-10-31）。木の置き場のすぐ上に挟まり、
    // 木を閉じても空きが 24KB と 15KB に分かれて、段取りの一覧の受け場 34KB が取れなかった（「copy: no memory」）
    compose_free();
    const bool started = fjob_start(pick_move, (&src), path, items, n, (&dst),
                                    dst_dir, (d == (unsigned)cur), (&why));
    app_free_psram(pool);
    app_free_psram(items);
    if ((!started)) {
        want_list = true;
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "%s: %s", (pick_move ? "move" : "copy"),
                 (why ? why : "could not start"));
        set_msg(m);
        return;
    }
    char l[300];
    snprintf_clip(l, sizeof l, "[filer] %s %u item(s) %c:/%s -> %c:/%s",
                  (pick_move ? "move" : "copy"), n, drive_letter((unsigned)cur),
                  path, drive_letter(d), dst_dir);
    fio_log(l);
    sel_anchor = -1;
    marks_clear();
}

// 画面・プログラムから戻ったら一覧を読み直す。対応表で別のフォルダのプログラムを走らせたときは、元のフォルダとカーソルへ戻す（2026-11-06）
static void relist_back(void) {
    if ((!relist_after_view))
        return;
    relist_after_view = false;
    if (assoc_back.on) {
        assoc_back.on = false;
        cur = assoc_back.cur;
        cur_drv = assoc_back.drv;
        cur_auto = assoc_back.autosel;
        cur_ready = assoc_back.ready;
        snprintf(path, sizeof assoc_back.dir, "%s",
                 assoc_back.dir); // PS の path も 256
        snprintf(select_after, sizeof assoc_back.sel, "%s",
                 assoc_back.sel); // select_after も 128
        cursor = ((top = 0));
        list_valid = false;
    }
    want_list = true;
}

// ビュアーを閉じてファイラーに戻る
static void close_view(void) {
    if (((view == VIEW_IMAGE) && fpng_active()))
        fpng_abort();
    render_park_on =
        true; // ファイラーへ戻る（RGB555 の FB 取得と PSRAM を重ねない）
    view = VIEW_NONE;
    text_enable(true);
    relist_back();
    dirty = true;
}

// ---- CD のトラックを鳴らす（2026-10-05、モード 7 のスペクトログラムは 2026-10-30）----
#define C_CD_FG (TATTR(15, 0) | TATTR_BG_TRANS)
#define C_CD_DIM (TATTR(7, 0) | TATTR_BG_TRANS)
#define C_CD_ACC (TATTR(10, 0) | TATTR_BG_TRANS)

// モード 7 の上 3 行と下 2 行に、再生位置と操作を出す（ビットマップは fcdviz.c）
// 行の [from, to) を空白で埋める（消してから書き直さない。2026-11-28）
static void cd_pad(unsigned row, unsigned from, unsigned to) {
    for (unsigned c = from; ((c < to) && (c < TEXT_COLS)); (c++))
        text_put(c, row, ' ', TATTR_CLEAR);
}
// CD の画面の文字（0〜2 行目と 23・24 行目）。【2026-11-28 ユーザー報告: 再生中に文字がちらつく】以前は 10 フレームごとに行を消して
// （text_clear_row）から書き直していた。消すとそのセルのグリフがその場で 0 になり、書き直した字の展開は後のアプリ時間に回るので、
// その間の 1 フレーム以上は字が消えて映った。いまは字のある所はその字で、残りは空白で上書きするだけ（同じ字のセルは書き替えにならず、
// 時間の数字など変わったセルだけが展開し直される）
static void draw_cd_screen(void) {
    uint32_t played = 0, total = 0, buffered = 0;
    bool buffering = false;
    const bool on =
        usbufi_play_status((&played), (&total), (&buffering), (&buffered));
    char l[96];
    unsigned n;
    if (on) {
        const uint32_t ps = ((played / 75u)), ts = ((total / 75u));
        snprintf(l, sizeof l,
                 " CD SPECTRUM   track %u / %u   %2lu:%02lu / %2lu:%02lu%s",
                 (cd_track_no + 1u), toc_n, (unsigned long)(ps / 60u),
                 (unsigned long)(ps % 60u), (unsigned long)(ts / 60u),
                 (unsigned long)(ts % 60u), (buffering ? "  buffering" : ""));
    } else
        snprintf(l, sizeof l, " CD SPECTRUM   track %u / %u",
                 (cd_track_no + 1u), toc_n);
    cd_pad(0, 0, 1);
    n = text_puts_clip(1, 0, l, (TEXT_COLS - 2u), (C_CD_FG | TATTR_BOLD));
    cd_pad(0, (1u + n), TEXT_COLS);
    cd_pad(1, 0, 2);
    text_puts(2, 1, "L", C_CD_ACC);
    cd_pad(1, 3, 22);
    text_puts(22, 1, "R", C_CD_ACC);
    cd_pad(1, 23, TEXT_COLS);
    cd_pad(2, 0, 1);
    n = text_puts(1, 2,
                  "Enter / Space / ESC / q : stop   r : range   F1 : legend",
                  C_CD_DIM);
    cd_pad(2, (1u + n), TEXT_COLS);
    cd_pad(23, 0, 1);
    n = text_puts(1, 23,
                  "44.1 kHz stereo   128 x 128 x 2   new column at right",
                  C_CD_DIM);
    cd_pad(23, (1u + n), TEXT_COLS);
    {
        const unsigned div = fcdviz_get_range();
        const unsigned top10 = ((22050u / (div * 100u)));
        snprintf(l, sizeof l,
                 "spectrum 0-%u.%u kHz (1/%u)   256-point FFT (Hann)",
                 (top10 / 10u), (top10 % 10u), div);
        cd_pad(24, 0, 1);
        n = text_puts(1, 24, l, C_CD_DIM);
        cd_pad(24, (1u + n), TEXT_COLS);
    }
}

// CD のスペクトログラムの凡例（F1、2026-11-10）。背景を不透明にしてスペクトログラムの上に出す
static void draw_cd_help(void) {
    for (unsigned y = 0; (y <= 22u); (y++))
        text_clear_row(y, TATTR(15, 0));
    text_puts(2, 1, "CD SPECTRUM   COLOUR LEGEND", (TATTR(15, 0) | TATTR_BOLD));
    text_puts(2, 3, "1 colour step = 1 dB      0 dBFS = colour 60",
              TATTR(7, 0));
    text_puts(4, 5, "  +3 dB   red             (63)", TATTR(7, 0));
    text_puts(4, 6, "   0 dB   red-orange      (60)", TATTR(7, 0));
    text_puts(4, 7, "  -3 dB   orange          (57)", TATTR(7, 0));
    text_puts(4, 8, "  -6 dB   amber           (54)", TATTR(7, 0));
    text_puts(4, 9, " -10 dB   yellow          (50)", TATTR(7, 0));
    text_puts(4, 10, " -15 dB   yellow-green    (45)", TATTR(7, 0));
    text_puts(4, 11, " -20 dB   green           (40)", TATTR(7, 0));
    text_puts(4, 12, " -30 dB   cyan-green      (30)", TATTR(7, 0));
    text_puts(4, 13, " -40 dB   cyan            (20)", TATTR(7, 0));
    text_puts(4, 14, " -50 dB   blue            (10)", TATTR(7, 0));
    text_puts(4, 15, " -59 dB   purple          ( 1)", TATTR(7, 0));
    text_puts(4, 16, " -60 dB   black (silence) ( 0)", TATTR(7, 0));
    text_puts(2, 19, "F1 / ESC: close", TATTR(7, 0));
}

// CD の画面をモード 7 へ。一覧の置き場を返してからビットマップ（64KB）を開く
static bool cd_mode7_start(void) {
    if (cd_mode7)
        return true;
    cd_prev_mode = screen_get_mode();
    remember_cursor();
    release_bufs();
    app_fb_keep = true;
    bm8_set_prefer_psram(
        true); // CD の音声の受け場（stage/jitter）を SRAM に残す
    bm8_set_cached_psram(
        true); // キャッシュ経由で書き込み、bm8_flush で書き戻す
    const char *e = screen_set_mode(SCREEN_TEXT_BM8);
    bm8_set_cached_psram(false);
    bm8_set_prefer_psram(false);
    app_fb_keep = false;
    if (e) {
        printf("[filer] CD: screen mode 7: %s\n", e);
        want_list = true;
        return false;
    }
    bm8_enable(true);
    cd_mode7 = true; // 失敗したら cd_mode7_stop で戻す
    if ((!fcdviz_start())) {
        printf("[filer] CD: no memory for the spectrum task\n");
        cd_mode7_stop();
        return false;
    }
    text_clear(TATTR_CLEAR);
    return true;
}

static void cd_mode7_stop(void) {
    if ((!cd_mode7))
        return;
    unsigned pushes = 0, gap = 0;
    fcdviz_task_stats((&pushes), (&gap));
    fcdviz_stop(); // 列を足すタスクを止めてからビットマップを閉じる
    {
        char m[96];
        snprintf(m, sizeof m, "[filer] CD: spectrum columns %u, max gap %u us",
                 pushes, gap);
        fio_log(m);
    }
    bm8_enable(false);
    app_fb_keep = true;
    if ((screen_get_mode() != cd_prev_mode))
        screen_set_mode(cd_prev_mode);
    app_fb_keep = false;
    if (bm8_is_open())
        bm8_close();
    cd_mode7 = false;
    cd_help = false;
    text_clear(TATTR_CLEAR);
    want_list = true;
    relist_after_view = true;
    dirty = true;
}

static void play_track(unsigned t) {
    if ((t >= toc_n))
        return;
    if ((!((toc_audio[(t / 8u)] >> (t % 8u)) & 1u))) {
        set_msg("CD: that is a data track");
        return;
    }
    cd_track_no = t;
    if ((!cd_mode7_start())) {
        set_msg("CD: no memory for the spectrum screen");
        return;
    }
    const char *e =
        usbufi_play_track(toc_start[t], (toc_start[(t + 1u)] - toc_start[t]));
    if (e) {
        cd_mode7_stop();
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "CD: %s", e);
        set_msg(m);
        return;
    }
    view = VIEW_CDPLAY;
    draw_cd_screen();
    char m[96];
    snprintf_clip(
        m, sizeof m,
        "[filer] CD: playing track %u (mode 7 spectrum, PSRAM free %lu KB, largest %lu KB)",
        (t + 1u), (unsigned long)(pmem_free_total() / 1024u),
        (unsigned long)(pmem_free_largest() / 1024u));
    fio_log(m);
}

static void log_cd(const char *what) {
    uint32_t played = 0, total = 0, buffered = 0;
    bool buffering = false;
    usbufi_play_status((&played), (&total), (&buffering), (&buffered));
    char m[96];
    snprintf(m, sizeof m,
             "[filer] CD: %s at %lu/%lu sectors, audio underruns %lu", what,
             (unsigned long)played, (unsigned long)total,
             (unsigned long)audio_stream_underruns);
    fio_log(m);
}

static void stop_cd(void) {
    log_cd("stopped");
    usbufi_play_stop();
    cd_mode7_stop();
    view = VIEW_NONE;
    dirty = true;
}

// テキストエディタ（2026-10-10、E）の書き込み先: exFAT・NTFS は fs_write、FAT（USB ストレージ・フロッピー）は usbfat_write_stream。
// 同じ名前のファイルは置き換える（コピーと同じ）
static bool editor_write(const char *p, uint32_t size,
                         uint32_t (*pull)(uint8_t *, uint32_t),
                         void (*done)(bool, const char *)) {
    select_drive_for_io();
    return ((cur_is_fs() ? fs_write(fs_vol(0), p, size, pull, done)
                         : usbfat_write_stream(p, size, pull, done)));
}

static void open_edit(void) {
    if ((((cur < 0) || (!list_valid)) || cd_tracks())) {
        set_msg("edit: choose a file");
        return;
    }
    if (((!in_root()) && (cursor == 0)))
        return;
    const unsigned k = ((cursor - (in_root() ? 0u : 1u)));
    if (((k >= fl.lst.n) || (fl_ent(k)->attr & USBFAT_ATTR_DIR))) {
        set_msg("edit: choose a file (not a folder)");
        return;
    }
    char name[128]; // 一覧の置き場を返すので、名前と大きさを先に写す
    snprintf(name, sizeof name, "%s", fl_name(k));
    const uint32_t size = fl_ent(k)->size;
    char *full = PS->open_full;
    snprintf(full, sizeof PS->open_full, "%s%s%s", path, (path[0] ? "/" : ""),
             name);
    select_drive_for_io();
    const bool writable =
        ((((drives[cur].kind != DRV_CD) && (drives[cur].kind != DRV_VCD)) &&
          ((!cur_is_fs()) || fs_writable(fs_vol(0)))));
    const char *why = NULL;
    release_bufs_for_open(); // ビュアーと同じく一覧と下書きの置き場を返す（読み込みの環 32KB のため。2026-11-01:
    // 一覧を持ったままだと取れず、エディタが開かなかった）。閉じたら読み直す
    if (fedit_open(full, name, size, writable, editor_write, (&why))) {
        show_help = false;
        drive_menu = false;
        view = VIEW_EDIT;
        relist_after_view = true;
        return;
    }
    reopen_list_after_failure();
    char m[TEXT_COLS + 1];
    snprintf(m, sizeof m, "edit: %s", (why ? why : "could not open"));
    set_msg(m);
}

static void enter(void) {
    if ((cur < 0))
        return;
    if (cd_tracks()) {
        play_track(cursor);
        return;
    }
    if ((!list_valid))
        return;
    if (((!in_root()) && (cursor == 0))) {
        go_up();
        return;
    }
    const unsigned k = ((cursor - (in_root() ? 0u : 1u)));
    if ((fl_ent(k)->attr & USBFAT_ATTR_DIR))
        go_into(fl_name(k));
    else
        open_file(k);
}

// 範囲選び（2026-10-18）: 起点からカーソルまで。".."（上のフォルダ）と CD のトラックは選べない
static bool sel_active(void) {
    return ((sel_anchor >= 0));
}
static bool in_sel(unsigned i) {
    if ((((sel_anchor < 0) || cd_tracks()) || ((!in_root()) && (i == 0))))
        return false;
    const unsigned a = (unsigned)sel_anchor, lo = (((a < cursor) ? a : cursor)),
                   hi = (((a < cursor) ? cursor : a));
    return (((i >= lo) && (i <= hi)));
}
static void sel_clear(void) {
    if ((sel_anchor >= 0)) {
        sel_anchor = -1;
        dirty = true;
    }
}
static void move_cursor(int delta);
static void sel_move(
    int delta) { // Shift+カーソルキー: 起点を置いてから動かす（全体を描き直す）
    if (((!view_count()) || cd_tracks()))
        return;
    if ((sel_anchor < 0))
        sel_anchor = (int)cursor;
    move_cursor(delta);
    part_a = ((part_b = -1));
    dirty = true;
}
static void plain_move(int delta) {
    sel_clear();
    move_cursor(delta);
} // 修飾キーなしで動かすと選びを解く（印は残す）
// 上下キー 1 つぶん: 端では反対の端へ回る（2026-11-16、ユーザー指示。ページ送り・Shift の範囲は端で止まる）
static void wrap_move(int delta) {
    const unsigned n = view_count();
    if ((((n > 1u) && (delta < 0)) && (cursor == 0u))) {
        plain_move((int)n);
        return;
    }
    if ((((n > 1u) && (delta > 0)) && ((cursor + 1u) >= n))) {
        plain_move((-(int)n));
        return;
    }
    plain_move(delta);
}
// Space（2026-10-24 ユーザー指示）: Shift で範囲を選んでいれば、その範囲に印を付けて範囲を解く。選んでいなければカーソルの項目の印を
// 付ける・外して、次の項目へ（PC-98 の FD と同じ）。".." と CD のトラックには付けない
static void space_key(void) {
    if ((((!view_count()) || cd_tracks()) || (!list_valid)))
        return;
    const unsigned off = ((in_root() ? 0u : 1u));
    if (sel_active()) {
        for (unsigned i = off; (i < view_count()); (i++))
            if (in_sel(i))
                mark_set((i - off), true);
        sel_anchor = -1;
    } else {
        if ((cursor >= off))
            mark_set((cursor - off), (!is_marked((cursor - off))));
        move_cursor(1);
    }
    part_a = ((part_b = -1));
    dirty = true;
}

// FD の Tab: 印を付けるだけでカーソルは動かさない
static void tab_key(void) {
    if ((((!view_count()) || cd_tracks()) || (!list_valid)))
        return;
    const unsigned off = ((in_root() ? 0u : 1u));
    if (sel_active()) {
        for (unsigned i = off; (i < view_count()); (i++))
            if (in_sel(i))
                mark_set((i - off), true);
        sel_anchor = -1;
    } else if ((cursor >= off)) {
        mark_set((cursor - off), (!is_marked((cursor - off))));
    }
    part_a = ((part_b = -1));
    dirty = true;
}

// FD の Home: 全部に印（1 つでも外れていれば付ける、全部付いていれば外す）
static void marks_all_key(void) {
    if ((((!view_count()) || cd_tracks()) || (!list_valid)))
        return;
    const unsigned off = ((in_root() ? 0u : 1u));
    bool any_off = false;
    for (unsigned i = off; (i < view_count()); (i++))
        if ((!is_marked((i - off))))
            any_off = true;
    for (unsigned i = off; (i < view_count()); (i++))
        mark_set((i - off), any_off);
    sel_anchor = -1;
    part_a = ((part_b = -1));
    dirty = true;
}

// FD の Shift+Home: 印の反転
static void marks_invert_key(void) {
    if ((((!view_count()) || cd_tracks()) || (!list_valid)))
        return;
    const unsigned off = ((in_root() ? 0u : 1u));
    for (unsigned i = off; (i < view_count()); (i++))
        mark_set((i - off), (!is_marked((i - off))));
    sel_anchor = -1;
    part_a = ((part_b = -1));
    dirty = true;
}

static void move_cursor(int delta) {
    const unsigned n = view_count();
    if ((!n))
        return;
    int c = (((int)cursor + delta));
    if ((c < 0))
        c = 0;
    if ((c >= (int)n))
        c = (((int)n - 1));
    const unsigned old = cursor;
    cursor = (unsigned)c;
    if ((cursor == old))
        return;
    if (((((cursor / PAGE) == (top / PAGE)) && (!dirty)) && (part_a < 0))) {
        part_a = (int)old;
        part_b = (int)cursor;
        return;
    }
    top = (((cursor / PAGE) * PAGE));
    dirty = true;
}

// ドライブの窓の F2（いまの文字で固定・解除）と F3（文字を決めて固定）。2026-11-16、積み残し #81
// 窓の i 番のドライブの表の行（無ければ -1。シリアルを読む前・区画を調べている間は -2）
static int drive_row(unsigned i) {
    const drive_t *d = (&drives[i]);
    if (d->scan)
        return -2;
    const char *ser = drive_serial(d);
    if ((!ser))
        return -2;
    return fdrvfix_find(d->kind, d->vid, d->pid, ser, d->blocks,
                        ((d->part == PART_NONE) ? FDRVFIX_PART_ANY : d->part));
}
static void drive_fix_to(unsigned i, bool on, char letter) {
    if ((drives[i].kind == DRV_SYS)) {
        set_msg("drive letter: S: is the system drive");
        return;
    }
    const int row = drive_row(i);
    if ((row == -2)) {
        set_msg(
            "drive letter: still reading the drive -- try again in a few seconds");
        return;
    }
    if ((row < 0)) {
        set_msg(
            "drive letter: this drive is not in DriveLetters.cfg yet -- try again in a few seconds");
        return;
    }
    const int r = fdrvfix_enable((unsigned)row, on, letter);
    const char L0 = ((letter ? letter : drives[i].letter));
    char m[96];
    if ((r == -1))
        snprintf(
            m, sizeof m,
            "drive letter: %u letters are fixed already (unfix one with F2)",
            (unsigned)FDRVFIX_ON_MAX);
    else if ((r == -2))
        snprintf(m, sizeof m, "drive letter: %c: is fixed for another device",
                 L0);
    else if ((r < 0))
        snprintf(m, sizeof m,
                 "drive letter: could not change DriveLetters.cfg");
    else if (on)
        snprintf(m, sizeof m, "drive letter: %c: is now fixed for this drive",
                 L0);
    else
        snprintf(m, sizeof m, "drive letter: %c: is no longer fixed", L0);
    set_msg(m);
}
static bool drive_fix_key(int key) {
    if (drv_fix_ask) {
        if ((key == KEY_ESC)) {
            drv_fix_ask = false;
            drive_dirty = true;
            return true;
        }
        const char c =
            (char)(((key >= 'a') && (key <= 'z')) ? (key - 32) : key);
        if (((c >= 'A') && (c <= 'Z'))) {
            drv_fix_ask = false;
            if ((c == 'S')) {
                set_msg("drive letter: S: is the system drive");
                return true;
            }
            if ((menu_cur < n_drives))
                drive_fix_to(menu_cur, true, c);
            drive_menu = false;
            dirty = true;
        }
        return true; // 待っている間はほかのキーを効かせない
    }
    if (((menu_cur >= n_drives) || ((key != KEY_F2) && (key != KEY_F3))))
        return false;
    if (((drives[menu_cur].kind == DRV_SYS) ||
         (drives[menu_cur].kind == DRV_VFD)) ||
        (drives[menu_cur].kind == DRV_VCD)) {
        set_msg("drive letter: cannot fix system or virtual drives");
        return true;
    }
    if ((key == KEY_F3)) {
        drv_fix_ask = true;
        drive_dirty = true;
        return true;
    }
    drive_fix_to(menu_cur, (!drives[menu_cur].fixed),
                 0); // F2: 有効・無効を切り替える（文字はいまのまま）
    drive_menu = false;
    dirty = true;
    return true;
}

static bool menu_key(int key) {
    // ドライブ文字を打てばそのドライブへ（FD と同じ。2026-10-09。L は選択画面を閉じるキーなので L: はカーソルで選ぶ）
    if (((((key != 'L') && (key != 'l')) &&
          (((key >= 'A') && (key <= 'Z')) || ((key >= 'a') && (key <= 'z')))) &&
         (drive_index((char)key) >= 0))) {
        menu_cur = (unsigned)drive_index((char)key);
        key = KEY_ENTER;
    }
    switch (key) {
    case KEY_UP:
        menu_cur =
            ((menu_cur ? (menu_cur - 1u) : (n_drives ? (n_drives - 1u) : 0u)));
        drive_dirty = true;
        return true; // 窓の中だけを描き直す（2026-11-05）。端で回る（2026-11-16）
    case KEY_DOWN:
        menu_cur = ((((menu_cur + 1u) < n_drives) ? (menu_cur + 1u) : 0u));
        drive_dirty = true;
        return true;
    case KEY_ENTER:
        if ((menu_cur < n_drives)) {
            cur = (int)menu_cur;
            cur_drv = drives[cur];
            cur_auto = false;
            path[0] = 0;
            cursor = ((top = 0));
            list_valid = false;
            toc_n = 0;
            select_after[0] = 0;
            cur_ready = drives[cur].ready;
            want_list = true;
        }
        drive_menu = false;
        break;
    case KEY_DEL:
    case KEY_BS:
        if (((menu_cur < n_drives) &&
             ((drives[menu_cur].kind == DRV_VFD) ||
              (drives[menu_cur].kind == DRV_VCD)))) {
            const unsigned slot =
                ((drives[menu_cur].kind == DRV_VCD)
                     ? drives[menu_cur].idx
                     : (unsigned)(drives[menu_cur].idx - USBFAT_VIMG_BASE));
            const char lt = drives[menu_cur].letter;
            char err[96];
            err[0] = 0;
            if (vimg_umount(slot, err, sizeof err)) {
                char m[TEXT_COLS + 1];
                snprintf(m, sizeof m, "unmounted %c:", lt);
                set_msg(m);
            } else {
                char m[TEXT_COLS + 1];
                snprintf_clip(m, sizeof m, "umount %c:: %s", lt,
                              (err[0] ? err : "failed"));
                set_msg(m);
            }
            drive_menu = false;
            scan_drives();
            dirty = true;
            return true;
        }
        return false;
    case 'L':
    case 'l':
    case KEY_F(4):
        drive_menu = false;
        break; // F4 も L と同じ（2026-10-17）
    default:
        return false;
    }
    dirty = true; // 選んだ・閉じた: 下の一覧ごと描き直す
    return true;
}

void filer_init(void) { // 起動時（映像を始める前なので PSRAM へ書いてよい）
    PS = pmem_alloc(sizeof *PS, 4, VMEM_HEAP_HIGH, "filer state");
    if ((!PS)) {
        printf("[filer] no PSRAM for the filer state\n");
        return;
    }
    memset(PS, 0, sizeof *PS);
    settings_start(); // 表示の言語・IME・キーボードロケールを S: の SystemSettings.cfg から
    fmenu_start(); // コンテキストメニューの設定（S:/SystemSettings/ContextMenu.cfg、2026-11-14）
    fdrvfix_start(); // ドライブ文字の固定（S:/SystemSettings/DriveLetters.cfg、2026-11-16）
    fassoc_start(); // 拡張子と起動するプログラムの対応表（S:/SystemSettings/FileTypes.cfg、2026-11-06）
    dirty = true;
}
void filer_enter(void) {
    render_park_on = true;
    // ファイラー復帰時に FB が解放されたままなら再取得してモード 2 に戻す（2026-11-24）
    if (((!app_fb_is_allocated()) && app_fb_alloc(0u, 0u))) {
        app_fb_keep = true;
        if ((!screen_set_mode(SCREEN_TEXT_FB)))
            vga_set_fb_visible(true);
        app_fb_keep = false;
    }
    dirty = true;
    want_list = ((cur >= 0));
    text_enable(true);
}
// シェル・言語の画面へ移る（遠隔コマンドから Python を始めるときなど。2026-11-03）。
// ファイラータスクは次のアプリ時間に終わり、監督タスクがこの画面を回す。
void filer_begin_language(void) {
    view = VIEW_RUBY;
    relist_after_view = true;
    show_help = false;
    drive_menu = false;
}
void filer_release_sram(void) {
    release_bufs();
}
// テスト用アプリへ行くとき（F10）: 一覧の置き場に加えて、exFAT・NTFS のボリュームも閉じて SRAM を返す。
// 【2026-10-09】filer_leave に入れたら、PNG を開くとき（一覧の置き場を返すために filer_leave を呼ぶ）にもボリュームを閉じてしまい、
// 読み出し元が無くなって PNG が開けなかった
void filer_leave_app(void) {
    if ((fs_vol(0) && (!fs_busy(fs_vol(0))))) {
        fs_close(fs_vol(0));
        fsrc_use_fs(NULL);
    }
    filer_leave();
}

// 一覧の置き場（約 35KB）と下書きの置き場（14.4KB）を SRAM のアリーナへ返す。戻ったら読み直す・取り直す
// （テスト用アプリへ行くとき・Ruby を走らせるとき。2026-10-17 から Ruby でも: 画面モード 3 のローレゾ面のため）
static void release_bufs(void) {
    if ((have_bufs && (!fl.busy))) {
        (void)vmem_move_unregister(fl.lst.ents);
        (void)vmem_move_unregister(fl.order);
        app_free(fl.lst.ents);
        app_free_psram(fl.lst.pool);
        app_free(fl.order);
        fl.lst.ents = NULL;
        fl.lst.pool = NULL;
        fl.order = NULL;
        fl.sorted =
            true; // 読み終えた一覧が残っていても並べ替えない（置き場が無い。戻ったら読み直す）
        fl.done =
            false; // 読み終えた一覧も捨てる（取り込むと NULL を読む。2026-11-16）
        have_bufs = false;
        list_valid = false;
    }
    compose_free();
}

// SRAM が足りないとき（exFAT・NTFS の読み書きの受け場・作業場、2026-10-31）: 一覧の置き場と下書きの置き場（14KB）を返す（appmem.h）。
// 一覧はあとで読み直す。一覧を読んでいる最中・一覧を使う画面（コピー先の木）の間は一覧を返さない。下書きは描くときに取り直す
// （取れなければ下書きなしで描く）。コピーの最中はファイラーが進みを描くたびに下書きを取り直し、空きの真ん中に挟まっていた
bool app_sram_reclaim(void) {
    bool did =
        ((text_trim() != 0)); // 字の無い行のグリフ（1,280 B ずつ。2026-11-13）
    // 使っていない exFAT・NTFS のボリュームを閉じる（1 つ約 6KB。2026-11-09: 結果の窓が開いている間や、
    // FAT のドライブへ移ったあとに残っていて、FAT の名前の作業場 2.3KB が取れないことがあった）
    if ((((((!ftree_active()) && (!fjob_active())) && (!fcopy_active())) &&
          (!fdel_active())) &&
         (!fsplit_active()))) {
        for (unsigned slot = 0; (slot < 2); (slot++)) {
            fsvol_t *v = fs_vol(slot);
            if (((!v) || fs_busy(v)))
                continue;
            const bool current =
                (((((cur >= 0) && (drives[cur].kind == DRV_MSC)) &&
                   ((drives[cur].pfs == PFS_EXFAT) ||
                    (drives[cur].pfs == PFS_NTFS))) &&
                  fs_vol_is(v, drives[cur].idx, drives[cur].plba)));
            if (current)
                continue;
            fs_close(v);
            fsrc_use_fs(NULL);
            did = true;
        }
    }
    if (((have_bufs && (!fl.busy)) && (!ftree_active()))) {
        remember_cursor();
        release_bufs();
        want_list = true;
        dirty = true;
        did = true;
    } else if ((compose && (!compose_psram))) {
        compose_free();
        did = true;
    }
    if (did)
        fio_log(
            "[filer] gave SRAM back for a read / write (the list is read again afterwards)");
    return did;
}

void filer_leave(void) {
    if ((view == VIEW_CDPLAY)) {
        usbufi_play_stop();
        cd_mode7_stop();
        view = VIEW_NONE;
    }
    if ((view == VIEW_ADC)) {
        fadc_close();
        view = VIEW_NONE;
    } // テスト用アプリへ行くときは止める
    if ((view == VIEW_CLOCK)) {
        fclock_close();
        view = VIEW_NONE;
    }
    if ((view == VIEW_EDIT)) {
        fedit_close();
        view = VIEW_NONE;
    }
    remember_cursor(); // テスト用アプリから戻って読み直したら、ここへ
    release_bufs();    // テスト用アプリのローレゾ面のため
}

// F6 表示ページを 0 -> 1 -> 2 -> 3 -> 0 と回す（2026-10-05。書き込みページは 2026-11-15 に外した）
static void fb_page_key(void) {
    const unsigned n = app_fb_pages();
    if ((!n))
        return;
    app_fb_set_disp(((app_fb_disp() + 1u) % n));
    char m[64];
    snprintf(m, sizeof m, "[filer] framebuffer page: display %u, write %u",
             app_fb_disp(), app_fb_write());
    fio_log(m);
    dirty = true;
}

// ---- キー（2026-10-17 に段ごとの関数に分けた。判定の順はそのまま）----
// 段: modal_key（確かめ・途中の窓）-> view_key（一覧の代わりに出す画面）-> overlay_key（重ねる窓と共通のキー）-> list_key（一覧）。
// どの段も、取ったら true（あとの段へ渡さない）。キーの一覧表（scripts/make_keysheet.py）はこの範囲の case と key == を読む

// F2 / F3（と pages なら F6）: どの画面でも同じ。取ったら true
static bool screen_key(int key, bool pages) {
    if ((key == KEY_F2)) {
        vga_set_fb_visible((!vga_fb_visible()));
        return true;
    }
    if ((key == KEY_F3)) {
        text_enable((!text_enabled()));
        return true;
    }
    if ((pages && (key == KEY_F(6)))) {
        fb_page_key();
        return true;
    }
    return false;
}
static void screen_reset(void) {
    vga_set_fb_visible(true);
    text_enable(true);
} // ESC: FB とテキスト面を出す

// 途中の仕事（コピー・ZMODEM）: ESC で止める。F3 だけは効かせる
static bool busy_key(int key, void (*cancel)(void), const char *stopping) {
    if ((key == KEY_ESC)) {
        cancel();
        set_msg(stopping);
    } else if ((key == KEY_F3))
        text_enable((!text_enabled()));
    return true;
}

static bool modal_key(int key) {
    if (settings_menu) {
        settings_key(key);
        return true;
    } // 設定の窓（2026-10-25）
    if (reboot_menu) {
        reboot_key(key);
        return true;
    } // 再起動の確かめ: ほかのキーは効かせない
    if (fsck_menu) {
        fsck_key(key);
        return true;
    } // S: の検査の窓（2026-11-13）
    if (attr_menu) {
        attr_key(key);
        return true;
    } // 属性を変える窓（2026-10-16）
    if (fcopy_active())
        return busy_key(key, fcopy_cancel, "copy: stopping...");
    if (fdel_active())
        return busy_key(key, fdel_cancel, "delete: stopping...");
#if SGNANO_RUBY
    if (fzm_active())
        return busy_key(key, fzm_cancel,
                        "ZMODEM: stopping..."); // ZMODEM の途中（2026-10-16）
#endif
    if (del_confirm) { // 消す確かめの窓: Y か「はい」+ Enter で消す。N・ESC・「いいえ」でやめる。ほかのキーは効かせない
        if ((key == KEY_LEFT)) {
            del_sel = 0;
            dirty = true;
            return true;
        } // 左が「はい」、右が「いいえ」、Tab で入れ替え
        if ((key == KEY_RIGHT)) {
            del_sel = 1;
            dirty = true;
            return true;
        }
        if ((key == KEY_TAB)) {
            del_sel ^= 1u;
            dirty = true;
            return true;
        }
        const bool yes = ((((key == 'y') || (key == 'Y')) ||
                           ((key == KEY_ENTER) && (del_sel == 0))));
        const bool no =
            (((((key == 'n') || (key == 'N')) || (key == KEY_ESC)) ||
              ((key == KEY_ENTER) && (del_sel == 1))));
        if ((yes || no)) {
            del_confirm = false;
            dirty = true;
            if (yes)
                do_delete();
        } // やめたら知らせは出さずに戻る
        return true;
    }
    return false;
}

static bool view_key(int key) {
    switch (view) {
    case VIEW_ADC: // ADC の入力: F2 / F3 / F6 / F7 は共通、q / ESC で抜ける
        if (screen_key(key, true))
            return true;
        if ((key == KEY_ESC))
            screen_reset();
        fadc_key(key);
        return true;
    case VIEW_EDIT:
        fedit_key(key);
        return true; // エディタ（2026-10-10）: すべてのキーを取る
#if SGNANO_RUBY
    case VIEW_RUBY:
        rb_key(key);
        return true; // Ruby（2026-10-11）: ESC で止める・終わったら何かキーで戻る
#endif
    case VIEW_CLOCK: // 時計（2026-10-10）: F2 / F3 は共通、ほかは fclock へ
        if ((!screen_key(key, false)))
            fclock_key(key);
        return true;
    case VIEW_ATA: // IDENTIFY の表示: F2 / F3 / F6 / F7 は共通、ほかは fata へ
        if (screen_key(key, true))
            return true;
        if ((key == KEY_ESC))
            screen_reset();
        fata_key(key);
        return true;
    case VIEW_TEXT: // テキスト・ダンプ: F2 / F3 / F6 / F7 / ESC は共通、ほかはビュアーへ
        if (ftext_inputting()) {
            ftext_key(key);
            return true;
        } // 検索の欄を打っている間はすべてビュアーへ（IME の F6 / F7・ESC。2026-11-15）
        if (screen_key(key, true))
            return true;
        if ((key == KEY_ESC))
            screen_reset();
        ftext_key(key);
        return true;
    case VIEW_CDPLAY: // CD の再生中: F2 / F3 / F6 / F7 は共通、r でレンジ切替、Enter / Space / ESC / q で止める
        if (screen_key(key, true))
            return true;
        if ((key == KEY_F1)) {
            cd_help = (!cd_help);
            dirty = true;
            return true;
        } // 凡例（2026-11-10）
        if (((key == 'r') || (key == 'R'))) {
            (void)fcdviz_cycle_range();
            dirty = true;
            return true;
        } // 周波数レンジ切替（2026-11-26）
        if ((cd_help && (key == KEY_ESC))) {
            cd_help = false;
            dirty = true;
            return true;
        } // ヘルプを閉じる
        if ((((((key == KEY_ENTER) || (key == ' ')) || (key == KEY_ESC)) ||
              (key == 'q')) ||
             (key == 'Q'))) {
            cd_help = false;
            stop_cd();
        }
        return true;
    case VIEW_IMAGE: // 画像の表示中: F1 / F2 / F3 / F6 / F7 / Shift+F2 / F3 のほかは戻る（ESC は戻ってから下でも効く）
        if ((((((((key != KEY_F1) && (key != KEY_F2)) && (key != KEY_F3)) &&
                (key != KEY_F(6))) &&
               (key != KEY_F(7))) &&
              (key != KEY_SHIFT_F(2))) &&
             (key != KEY_SHIFT_F(3)))) {
            close_view();
            if ((key != KEY_ESC))
                return true;
        }
        return false;
    default:
        return false;
    }
}

// 重ねる窓（F1 ヘルプ・Shift+F1 属性の見本・Shift+F4 EDID・F10 EP の一覧）は一度に 1 つ
static void show_only(bool *which) {
    const bool on = (!(*which));
    show_help = ((show_attr = ((show_edid = ((show_usbep = false))))));
    *which = on;
    usbep_dirty = false;
    dirty = true;
}

// フォント ROM のライセンス（Shift+F7 と Ctrl+Alt+F9 の両方から）
static void open_license(void) {
    const char *why = NULL;
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    show_help = ((show_attr = ((show_edid = ((show_usbep = false))))));
    drive_menu = false;
    release_bufs_for_open();
    if (flicense_open((&why))) {
        view = VIEW_TEXT;
        relist_after_view = true;
    } else {
        reopen_list_after_failure();
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "license: %s", (why ? why : "could not open"));
        set_msg(m);
    }
}

static bool overlay_key(int key) {
    if (name_input) {
        name_key(key);
        return true;
    } // 新しいファイルの名前を打っている（ESC はここで欄を閉じる）
    if ((drive_menu && drive_fix_key(key)))
        return true; // ドライブの窓の F2 / F3（文字の固定。2026-11-16）
    if ((show_usbep &&
         ((key == 'u') ||
          (key ==
           'U')))) { // EP 一覧を出しているとき: 手で列挙し直す（2026-11-19）
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        if ((usbep_enum_ms && ((now - usbep_enum_ms) <
                               USBEP_ENUM_WAIT_MS))) { // 10 秒に 1 度だけ
            char m[64];
            snprintf(m, sizeof m, "USB: wait %u s",
                     (unsigned)(((USBEP_ENUM_WAIT_MS - (now - usbep_enum_ms)) +
                                 999u) /
                                1000u));
            set_msg(m);
            return true;
        }
        usbep_enum_ms = now;
        usbkbd_restart();
        usbep_log = 0;
        usbep_dirty = true;
        set_msg("USB: enumerating again");
        fio_log("[filer] usb: enumerating again (U)");
        return true;
    }
    if ((key ==
         KEY_ESC)) { // 窓・範囲・印を先に閉じる。何も無ければサブフォルダから上へ（2026-11-15）
        const bool window =
            (((((show_help || drive_menu) || show_attr) || show_edid) ||
              show_usbep));
        const bool selected = ((sel_active() || (n_marks != 0)));
        sel_anchor = -1;
        marks_clear();
        show_help = false;
        drive_menu = false;
        show_attr = false;
        show_edid = false;
        show_usbep = false;
        screen_reset();
        if ((((!window) && (!selected)) && (!in_root())))
            go_up();
        dirty = true;
        return true;
    }
    if ((show_help &&
         ((key == KEY_LEFT) ||
          (key == KEY_RIGHT)))) { // ヘルプのページを替える（2026-10-17）
        help_page =
            (((help_page +
               ((key == KEY_RIGHT) ? 1u : ((unsigned)HELP_PAGES - 1u))) %
              (unsigned)HELP_PAGES));
        dirty = true;
        return true;
    }
    if ((show_attr &&
         ((key == KEY_LEFT) ||
          (key == KEY_RIGHT)))) { // 属性の見本のページを替える（2026-10-27）
        attr_page = (uint8_t)((attr_page +
                               ((key == KEY_RIGHT) ? 1u : (ATTR_PAGES - 1u))) %
                              ATTR_PAGES);
        dirty = true;
        return true;
    }
    if ((key == KEY_F1)) {
        if ((!show_help))
            help_page = 0;
        show_only((&show_help));
        return true;
    } // 開くときは 1 ページ目から
    if ((key == KEY_SHIFT_F(1))) {
        if ((!show_attr))
            attr_page = 0;
        show_only((&show_attr));
        return true;
    } // 開くときは 1 ページ目から
    if ((key == KEY_SHIFT_F(4))) {
        show_only((&show_edid));
        return true;
    }
    if ((key == KEY_SHIFT_F(7))) {
        open_license();
        return true;
    } // フォント ROM のライセンス（画像表示中など）
    if (screen_key(key, true))
        return true;
    if (((key == KEY_SHIFT_F(2)) || (key == KEY_SHIFT_F(3)))) {
        fbop_start(((key == KEY_SHIFT_F(2)) ? 1 : 2));
        return true;
    }
    if ((drive_menu && menu_key(key)))
        return true;
    return false;
}

// ---- 一覧のキーの、長めの仕事 ----
static void ask_reboot(
    void) { // Shift+F12 / Ctrl+Alt+Del: 再起動の確かめ（2026-10-10 / 2026-10-28）
    if (fio_wr_busy) {
        set_msg("reboot: wait -- a file is being written");
        return;
    }
    reboot_menu = true;
    reboot_sel = 1;
    show_help = false;
    drive_menu = false;
    dirty = true;
}
static void open_clock(void) { // F11: 時計（2026-10-10）
    const char *why = NULL;
    if (fclock_open((&why))) {
        show_help = false;
        drive_menu = false;
        view = VIEW_CLOCK;
    } else {
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "clock: %s", (why ? why : "?"));
        set_msg(m);
    }
}
static void open_adc(
    void) { // Shift+F10: ADC のステレオ入力を 96kHz で取り込んでボイス 0 から鳴らす（2026-10-09）
    if ((view == VIEW_CDPLAY)) {
        set_msg("ADC in: stop the CD first");
        return;
    }
    const char *why = NULL;
    if (fadc_open((&why))) {
        show_help = false;
        drive_menu = false;
        view = VIEW_ADC;
    } else {
        char m[TEXT_COLS + 1];
        snprintf(m, sizeof m, "ADC in: %s", (why ? why : "could not start"));
        set_msg(m);
    }
}
static void
forget_list(void) { // 媒体が変わる: 一覧と TOC を捨てて、ルートから読み直させる
    path[0] = 0;
    cursor = ((top = 0));
    select_after[0] = 0;
    list_valid = false;
    toc_n = 0;
    dirty = true;
}
static void
eject_key(void) { // J: 媒体を取り出す（FDD・LS-120・CD、2026-10-11）
    if ((((cur < 0) || (drives[cur].kind == DRV_MSC)) ||
         (drives[cur].kind == DRV_SYS))) {
        set_msg("Eject: only floppy / LS-120 / CD drives");
        return;
    }
    if ((view == VIEW_CDPLAY)) {
        set_msg("Eject: stop the CD first");
        return;
    }
    if ((!usbufi_eject(drives[cur].idx))) {
        set_msg("Eject: the drive is busy");
        return;
    }
    forget_list();
    set_msg("Eject: requested");
    fio_log("[filer] eject requested");
}
static void reload_key(void) { // Ctrl+R / Ctrl+Alt+F5: 読み直す
    fassoc_start();
    fmenu_start();
    fdrvfix_start(); // 対応表・コンテキストメニュー・ドライブ文字の固定の設定も読み直す（2026-11-14: 読み直すと書いてあるのに読んでいなかった）
    if (((cur >= 0) &&
         (drives[cur].kind ==
          DRV_CD))) { // CD は媒体を入れ替えたかもしれない: TOC から読み直す（2026-10-09）
        if ((!usbufi_reprobe(drives[cur].idx))) {
            set_msg("CD: the drive is busy");
            return;
        }
        forget_list();
        set_msg("CD: reading the disc...");
        fio_log("[filer] CD: re-reading the disc (F5)");
        return;
    }
    if (((cur >= 0) && (drives[cur].kind == DRV_MSC))) {
        fio_log("[filer] F5: reading the partitions again");
        rescan_partitions();
        return;
    }
    remember_cursor();
    want_list = true;
}
static void open_drive_menu(void) { // L / F4: ドライブを選ぶ
    drv_fix_ask = false;
    drive_menu = true;
    menu_cur = (((cur >= 0) ? (unsigned)cur : 0u));
    drive_dirty = true; // 窓だけを描く（全体の描き直しを待たない。2026-11-05）
    for (unsigned i = 0; (i < n_drives);
         (i++)) { // ドライブの並びをログにも（画面を見られないときのため）
        char d[56], l[80];
        drive_desc((&drives[i]), d, sizeof d);
        snprintf(l, sizeof l, "[filer] drive %c: %s", drive_letter(i), d);
        fio_log(l);
    }
}

// ---- コンテキストメニュー（2026-11-14、ユーザー指示）----
// カーソルの項目にメニューキー（か Ctrl+Enter）: その項目にできる操作を、項目のそばの小さな窓に並べる。上下で選ぶ、Enter で決定、ESC でやめる。
// 並べる中身は S:/SystemSettings/ContextMenu.cfg（fmenu.c。拡張子ごとの「名前 = 操作」）。操作は組み込み（@open など）かプログラム
static unsigned
utf8_cells(const char *s) { // 画面の桁（ASCII は 1、ほかは 2 と数える）
    unsigned n = 0;
    for (const unsigned char *p = (const unsigned char *)s; (*p); (p++)) {
        if (((*p) < 0x80u))
            n++;
        else if ((((*p) & 0xC0u) != 0x80u))
            n += 2u;
    }
    return n;
}
#define CTX_WP_IDX                                                             \
    0xFFu // 組み込み壁紙項目（ContextMenu.cfg に @wallpaper が無い既存環境用）
static void font_install_key(void); // コンテキストメニューの @fontinstall
static const char *ctx_item_label(uint8_t idx) {
    return (((idx == CTX_WP_IDX) ? L("壁紙に設定") : fmenu_label(idx)));
}
static const char *ctx_item_action(uint8_t idx) {
    return (((idx == CTX_WP_IDX) ? "@wallpaper" : fmenu_action(idx)));
}
static void draw_ctx_menu(void) {
    for (unsigned i = 0; (i < ctx_n); (i++)) {
        const uint16_t a = (((i == ctx_sel) ? C_CURSOR : C_BOX));
        for (unsigned k = 0; (k < ctx_w); (k++))
            text_put((ctx_x + k), (ctx_y + i), ' ', a);
        text_puts_clip((ctx_x + 1), (ctx_y + i), ctx_item_label(ctx_idx[i]),
                       (ctx_w - 2u), a);
    }
    filer_frame(ctx_x, ctx_y, ctx_w, ctx_n);
}
static void open_ctx_menu(void) {
    if (((((cur < 0) || (!list_valid)) || cd_tracks()) || (!view_count())))
        return;
    if (((!in_root()) && (cursor == 0)))
        return; // ".." には出さない
    const unsigned k = ((cursor - (in_root() ? 0u : 1u)));
    const char *name = fl_name(k);
    const bool is_dir = (((fl_ent(k)->attr & USBFAT_ATTR_DIR) != 0));
    const char *dot = ((is_dir ? NULL : strrchr(name, '.')));
    ctx_n = fmenu_match((dot ? (dot + 1) : ""), is_dir, ctx_idx, FMENU_ITEMS);
    // PNG ファイルで ContextMenu.cfg に @wallpaper がまだ無い場合でも「壁紙に設定」を選べるようにする（2026-11-24）
    if (((((!is_dir) && dot) && (!strcasecmp((dot + 1), "png"))) &&
         (ctx_n < FMENU_ITEMS))) {
        bool has_wp = false;
        for (unsigned i = 0; (i < ctx_n); (i++))
            if ((!strcmp(fmenu_action(ctx_idx[i]), "@wallpaper"))) {
                has_wp = true;
                break;
            }
        if ((!has_wp)) {
            const unsigned pos =
                (((ctx_n > 0) ? 1u : 0u)); // 「表示」のすぐ下に差し込む
            for (unsigned i = ctx_n; (i > pos); (i--))
                ctx_idx[i] = ctx_idx[(i - 1u)];
            ctx_idx[pos] = CTX_WP_IDX;
            ctx_n++;
        }
    }
    if ((!ctx_n)) {
        set_msg("menu: nothing for this item (ContextMenu.cfg)");
        return;
    }
    unsigned w = 0;
    for (unsigned i = 0; (i < ctx_n); (i++)) {
        const unsigned c = utf8_cells(ctx_item_label(ctx_idx[i]));
        if ((c > w))
            w = c;
    }
    ctx_w = ((((w + 2u) > 60u) ? 60u : (w + 2u)));
    // 項目のすぐ下（入らなければ上）、名前の頭から少し右
    const unsigned slot = (((cursor >= top) ? (cursor - top) : 0u));
    const unsigned ix = (((slot / LIST_ROWS) * COL_W)),
                   iy = ((LIST_TOP + (slot % LIST_ROWS)));
    ctx_x = ((ix + 6u));
    if (((ctx_x + ctx_w) > TEXT_COLS))
        ctx_x = ((TEXT_COLS - ctx_w));
    const unsigned bottom = (((LIST_TOP + LIST_ROWS) + 1u)); // 26 行目まで使う
    if ((((iy + 1u) + ctx_n) <= bottom))
        ctx_y = ((iy + 1u));
    else if ((iy >= (ctx_n + 2u)))
        ctx_y = ((iy - ctx_n));
    else
        ctx_y = ((bottom - ctx_n));
    ctx_sel = 0;
    ctx_menu = true;
    ctx_dirty = true;
    show_help = false;
    drive_menu = false;
}
// ---- 時刻を合わせる窓（2026-11-16、ユーザー指示）: 起動バナーのあと 30 秒たっても NTP で合わなければ 1 度だけ出す ----
#define TIME_PROMPT_MS 45000u // 起動から（バナー 14 秒 + 30 秒、少し余裕）
static bool time_prompted;
static void time_prompt_poll(void) {
    if (time_prompted) { // 出している間に NTP で合ったら閉じる
        if (((name_input && name_time) && rtc_syncs())) {
            name_input = false;
            name_time = false;
            ime_cancel();
            dirty = true;
            set_msg("clock: set by NTP");
        }
        return;
    }
    if (((rtc_syncs() || rtc_manual()) ||
         (to_ms_since_boot(get_absolute_time()) < TIME_PROMPT_MS)))
        return;
    if ((((((view != VIEW_NONE) || name_input) || drive_menu) || show_help) ||
         msg[0]))
        return; // ほかの窓が閉じてから
    time_prompted = true;
    rtc_tm_t t;
    if ((!rtc_local((&t), NULL)))
        rtc_build_date((&t));
    snprintf(name_buf, sizeof name_buf, "%04d-%02d-%02d %02d:%02d", t.year,
             t.mon, t.day, t.hour, t.min);
    name_len = (unsigned)strlen(name_buf);
    name_cur = name_len;
    ime_cancel();
    name_input = true;
    name_dir = false;
    name_ren = false;
    name_cmd = false;
    name_time = true;
    name_arc = false;
    dirty = true;
}
static void time_set_enter(void) {
    ime_cancel();
    name_input = false;
    name_time = false;
    dirty = true;
    int v[6] = {0, 0, 0, 0, 0, 0}, n = 0;
    for (const char *p = name_buf;
         ((*p) && (n < 6));) { // 数の並び（区切りは何でもよい）
        while (((*p) && (((*p) < '0') || ((*p) > '9'))))
            p++;
        if ((!(*p)))
            break;
        int x = 0;
        while ((((*p) >= '0') && ((*p) <= '9')))
            x = (((x * 10) + ((*(p++)) - '0')));
        v[(n++)] = x;
    }
    name_buf[0] = 0;
    name_len = 0;
    if (((((((((((n < 5) || (v[0] < 2020)) || (v[0] > 2099)) || (v[1] < 1)) ||
              (v[1] > 12)) ||
             (v[2] < 1)) ||
            (v[2] > 31)) ||
           (v[3] > 23)) ||
          (v[4] > 59)) ||
         (v[5] > 59))) {
        set_msg("clock: write it as 2026-11-16 12:34");
        time_prompted = false;
        return; // もう 1 度出す
    }
    const rtc_tm_t t = {v[0], v[1], v[2], v[3], v[4], v[5], 0};
    rtc_set_manual(rtc_from_local((&t)));
    char m[64];
    snprintf(m, sizeof m, "clock: set to %04d-%02d-%02d %02d:%02d", v[0], v[1],
             v[2], v[3], v[4]);
    set_msg(m);
}

// コマンドの行を語に分ける（"..." で空白を含む語。2026-11-16、コンテキストメニューの ?）。語の数（プログラムを含む）
static int split_cmd(const char *line, char *prog, unsigned prog_n,
                     char (*args)[200], int max_args) {
    int n = 0;
    const char *p = line;
    for (;;) {
        while ((((*p) == ' ') || ((*p) == '\t')))
            p++;
        if ((!(*p)))
            break;
        char w[400];
        unsigned k = 0;
        bool q = false;
        while (((*p) && (q || (((*p) != ' ') && ((*p) != '\t'))))) {
            if (((*p) == '"')) {
                q = (!q);
                p++;
                continue;
            }
            if (((k + 1u) < sizeof w))
                w[(k++)] = (*p);
            p++;
        }
        w[k] = 0;
        if ((n == 0))
            snprintf_clip(prog, prog_n, "%s", w);
        else if (((n - 1) < max_args))
            snprintf_clip(args[(n - 1)], 200, "%s", w);
        n++;
    }
    return n;
}
static void ctx_cmd_run(void) { // ? の窓で Enter
    ime_cancel();
    name_input = false;
    name_cmd = false;
    dirty = true;
    const int n = split_cmd(name_buf, PS->assoc_prog, sizeof PS->assoc_prog,
                            PS->assoc_args, FASSOC_ARGS);
    name_buf[0] = 0;
    name_len = 0;
    if ((n < 1)) {
        set_msg("menu: no command");
        return;
    }
    if (((n - 1) > FASSOC_ARGS)) {
        set_msg("menu: too many arguments (4 at most)");
        return;
    }
#if SGNANO_RUBY
    (void)run_assoc(PS->cmd_name, PS->cmd_abs, (n - 1), cmd_popup);
#endif
}
static void ctx_run(const char *act) {
    // 頭の印（2026-11-16、FD に倣う）: ? = 走らせる前にコマンドの行を窓で打ち直す、! = ファイラーの画面の上の窓で進み具合を見ながら
    bool ask = false, pop = false;
    while ((((*act) == '?') || ((*act) == '!'))) {
        if (((*act) == '?'))
            ask = true;
        else
            pop = true;
        act++;
        while (((*act) == ' '))
            act++;
    }
    if ((act[0] != '@')) { // プログラム（FileTypes.cfg と同じ書き方）
#if SGNANO_RUBY
        if ((((cur < 0) || (!list_valid)) || ((!in_root()) && (cursor == 0))))
            return;
        const char *name = fl_name((cursor - (in_root() ? 0u : 1u)));
        char cwd[264], file_abs[264 + 132];
        filer_cwd(cwd, sizeof cwd);
        snprintf(file_abs, sizeof file_abs, "%s%s%s", cwd,
                 ((cwd[0] && (cwd[(strlen(cwd) - 1)] == '/')) ? "" : "/"),
                 name);
        int argc = 0;
        if ((!fassoc_expand(act, file_abs, PS->assoc_prog,
                            sizeof PS->assoc_prog, PS->assoc_args, (&argc)))) {
            set_msg("menu: bad command in ContextMenu.cfg");
            return;
        }
        if (ask) { // 1 行にして窓へ（空白を含む語は "..."）
            snprintf(PS->cmd_name, sizeof PS->cmd_name, "%s", name);
            snprintf(PS->cmd_abs, sizeof PS->cmd_abs, "%s", file_abs);
            unsigned k = 0;
            for (int i = -1; (i < argc); (i++)) {
                const char *w =
                    (((i < 0) ? PS->assoc_prog : PS->assoc_args[i]));
                const bool sp = (((strchr(w, ' ') != NULL) || (!(*w))));
                const int r = snprintf((name_buf + k), (sizeof name_buf - k),
                                       "%s%s%s%s", ((i < 0) ? "" : " "),
                                       (sp ? "\"" : ""), w, (sp ? "\"" : ""));
                if (((r < 0) || ((unsigned)r >= (sizeof name_buf - k)))) {
                    set_msg("menu: the command line is too long");
                    name_buf[0] = 0;
                    return;
                }
                k += (unsigned)r;
            }
            name_len = k;
            name_cur = k;
            ime_cancel();
            cmd_popup = pop;
            name_input = true;
            name_dir = false;
            name_ren = false;
            name_cmd = true;
            name_time = false;
            name_arc = false;
            dirty = true;
            return;
        }
        (void)run_assoc(name, file_abs, argc, pop);
#else
        set_msg("menu: programs are not available in this build");
#endif
        return;
    }
    if ((!strcmp(act, "@open")))
        enter();
    else if ((!strcmp(act, "@view")))
        open_text_key(false);
    else if ((!strcmp(act, "@hex")))
        open_text_key(true);
    else if ((!strcmp(act, "@edit")))
        open_edit();
    else if ((!strcmp(act, "@copy")))
        ask_copy_move(false);
    else if ((!strcmp(act, "@move")))
        ask_copy_move(true);
    else if ((!strcmp(act, "@rename")))
        start_rename();
    else if ((!strcmp(act, "@delete")))
        ask_delete();
    else if ((!strcmp(act, "@attr")))
        ask_attr();
    else if ((!strcmp(act, "@wav")))
        render_wav_key();
    else if ((!strcmp(act, "@split")))
        split_join_key(false);
    else if ((!strcmp(act, "@join")))
        split_join_key(true);
    else if ((!strcmp(act, "@wallpaper"))) {
        const int k = cursor_file();
        if ((k >= 0)) {
            char full[264];
            cwd_abs(fl_name((unsigned)k), full, sizeof full);
            settings_set_wallpaper(full);
            char m[80];
            snprintf(m, sizeof m, "wallpaper: %.60s", fl_name((unsigned)k));
            set_msg(m);
        }
    } else if ((!strcmp(act, "@fontinstall")))
        font_install_key();
    else if ((!strcmp(act, "@tracker")))
        open_tracker_selected();
    else if (((!strcmp(act, "@arclist")) || (!strcmp(act, "@extract")))) {
        const int k = cursor_file();
        if ((k < 0))
            return;
        char full[264 + 262];
        cwd_abs(fl_name((unsigned)k), full, sizeof full);
        open_archive(full, (act[1] == 'e'));
    } else if ((!strcmp(act, "@zip")))
        arc_compress_key(ARC_KIND_ZIP, ARC_DEFLATE, ".zip");
    else if ((!strcmp(act, "@7z")))
        arc_compress_key(ARC_KIND_7Z, ARC_LZMA, ".7z");
    else if ((!strcmp(act, "@tgz")))
        arc_compress_key(ARC_KIND_TAR, ARC_GZIP, ".tar.gz");
    else if ((!strcmp(act, "@tbz2")))
        arc_compress_key(ARC_KIND_TAR, ARC_BZIP2, ".tar.bz2");
    else if ((!strcmp(act, "@txz")))
        arc_compress_key(ARC_KIND_TAR, ARC_XZ, ".tar.xz");
#if SGNANO_RUBY
    else if ((!strcmp(act, "@send")))
        zm_send_key();
    else if ((!strcmp(act, "@compile")))
        compile_ruby();
#endif
    else
        set_msg("menu: unknown action in ContextMenu.cfg");
}
// ---- フォントのインストール（2026-12-01、ユーザー指示）----
// 選んだフォントを Fonts.cfg のフォルダへ fjob で写し、写し終わってから索引
// （<名前>.ivs）を作る。写し先が同じファイルなら写さずに索引だけ作る。
// 【2026-12-02】する仕事はアプリタスク（filer_work）で行う。ファイラータスクの中で
// rbfs（S: の読み）を待つと、アプリタスクがファイラーの 1 フレームの終わりを待っていて
// S: の仕事が進まず、ウォッチドッグで再起動する（実機で確認）。
static bool finst_want, finst_pending, finst_built, finst_ok, finst_report;
static char finst_src[264], finst_src_dir[264], finst_name[256];
static char finst_dir[264], finst_dst[300], finst_msg[120];
static unsigned finst_src_drive;
static uint32_t finst_src_size, finst_src_mtime, finst_src_ctime, finst_size;
static uint8_t finst_src_attr;

// コンテキストメニューの @fontinstall（ファイラータスク）: 選んだフォントを覚えて、
// アプリタスクの filer_font_install_work に渡す。ここでは S: を読まない。
static void font_install_key(void) {
    if ((((cur < 0) || (!list_valid)) || cd_tracks())) {
        set_msg("font install: choose a font file");
        return;
    }
    if (((!in_root()) && (cursor == 0)))
        return;
    const int k = cursor_file();
    if ((k < 0)) {
        set_msg("font install: choose a font file");
        return;
    }
    const char *name = fl_name((unsigned)k);
    const char *dot = strrchr(name, '.');
    if ((((!dot) || (!name_ieq((dot + 1), "ttf"))) &&
         ((!dot) || (!name_ieq((dot + 1), "otf")))) &&
        ((!dot) || (!name_ieq((dot + 1), "ttc")))) {
        set_msg("font install: choose a .ttf, .otf or .ttc file");
        return;
    }
    if (fl.busy) {
        set_msg("busy");
        return;
    }
    if (((fjob_active() || fcopy_active()) || fzm_active())) {
        set_msg("font install: the drive is busy");
        return;
    }
    snprintf_clip(finst_name, sizeof finst_name, "%s", name);
    cwd_abs(name, finst_src, sizeof finst_src);
    snprintf_clip(finst_src_dir, sizeof finst_src_dir, "%s", path);
    finst_src_drive = (unsigned)cur;
    finst_src_size = fl_ent((unsigned)k)->size;
    finst_src_attr = fl_ent((unsigned)k)->attr;
    finst_src_mtime = fl_ent((unsigned)k)->mtime;
    finst_src_ctime = fl_ent((unsigned)k)->ctime;
    finst_want = true;
}

// アプリタスク（filer_work）: フォントフォルダを読み、写す（fjob）か、その場で索引を作る。
// 写しが終わったら索引を作り、窓を閉じたときに知らせる。
void filer_font_install_work(void) {
    if (finst_want) {
        finst_want = false;
        if ((!gfx_sys_font_dir(finst_dir, sizeof finst_dir))) {
            set_msg("font install: no font folder");
            return;
        }
        if ((finst_dir[1] != ':')) {
            set_msg("font install: the font folder is not an absolute path");
            return;
        }
        size_t dl = strlen(finst_dir);
        while (((dl > 3u) && (finst_dir[(dl - 1u)] == '/')))
            finst_dir[--dl] = 0; // 末尾の / を落とす（"A:/" は残す）
        bool d = false;
        uint32_t sz = 0;
        if (((rbfs_stat(finst_dir, (&d), (&sz)) != RBFS_OK) || (!d))) {
            const rbfs_err_t e = rbfs_mkdir(finst_dir);
            if (((e != RBFS_OK) && (e != RBFS_EEXIST))) {
                set_msg("font install: cannot make the font folder");
                return;
            }
        }
        // ドライブの頭（"A:/"）なら / を足さない（"A://font.ttc" になっていた。監査・低）
        snprintf_clip(finst_dst, sizeof finst_dst, "%s%s%s", finst_dir,
                      ((dl && (finst_dir[(dl - 1u)] == '/')) ? "" : "/"),
                      finst_name);
        if ((!strcasecmp(finst_src, finst_dst))) { // もう置き場にある
            char m[120];
            (void)font_install_make(finst_dst, m, sizeof m);
            snprintf_clip(finst_msg, sizeof finst_msg, "%s", m);
            finst_report = true;
            want_list = true;
            dirty = true;
            return;
        }
        int di = -1;
        for (unsigned i = 0; (i < n_drives); i++)
            if ((drive_letter(i) == finst_dir[0]))
                di = (int)i;
        if ((di < 0)) {
            set_msg("font install: the font drive is not there");
            return;
        }
        if (((drives[di].kind == DRV_SYS) || (drives[di].kind == DRV_CD))) {
            set_msg("font install: the font folder cannot be written");
            return;
        }
        const char *rel = finst_dir;
        if ((rel[1] == ':'))
            rel += 2;
        while ((*rel == '/'))
            rel++;
        const unsigned sd = finst_src_drive;
        const fjob_item_t item = {finst_name, finst_src_size, finst_src_attr,
                                  finst_src_mtime, finst_src_ctime};
        const fjob_src_t s = {
            drive_letter(sd),
            (((drives[sd].kind == DRV_CD)
                  ? FCOPY_SRC_ISO
                  : (((sd == (unsigned)cur) && cur_fsv()) ? FCOPY_SRC_FS
                                                          : FCOPY_SRC_FAT))),
            src_select, src_list,
            (((drives[sd].kind == DRV_CD) ? NULL : src_del))};
        const ftree_drive_t dd = {
            drive_letter((unsigned)di), (uint8_t)dst_kind((&drives[di])),
            drives[di].idx,
            (uint8_t)((drives[di].pfs == PFS_NTFS) ? FSV_NTFS : FSV_EXFAT),
            drives[di].plba};
        finst_size = finst_src_size;
        finst_pending = true;
        finst_built = false;
        finst_ok = false;
        finst_msg[0] = 0;
        const char *why = NULL;
        if ((!fjob_start(false, (&s), finst_src_dir, (&item), 1u, (&dd), rel,
                         ((unsigned)di == sd), (&why)))) {
            finst_pending = false;
            char m[TEXT_COLS + 1];
            snprintf(m, sizeof m, "font install: %s",
                     (why ? why : "could not start"));
            set_msg(m);
        }
        return;
    }
    if (((!finst_pending) && (!finst_report)))
        return;
    if (((finst_pending) && (!finst_built) &&
         (!fjob_copying()))) { // 写しが終わった（止めたかも）
        bool d = false;
        uint32_t sz = 0;
        if ((((rbfs_stat(finst_dst, (&d), (&sz)) == RBFS_OK) && (!d)) &&
             (sz == finst_size))) {
            char m[120];
            finst_ok = ((font_install_make(finst_dst, m, sizeof m) == 0));
            snprintf_clip(finst_msg, sizeof finst_msg, "%s", m);
        } else {
            finst_ok = false;
            snprintf_clip(finst_msg, sizeof finst_msg,
                          "font install: the copy was stopped");
        }
        finst_built = true;
        finst_report = true;
        want_list = true;
    }
    // 一覧の読み直し（msg を消す）と写しの窓が終わってから知らせる
    if (((((finst_report) && (!fjob_active())) && (!want_list)) &&
         ((!fl.busy) && (list_valid)))) {
        set_msg(finst_msg);
        finst_report = false;
        finst_pending = false;
        dirty = true;
    }
}

static void ctx_key(int key) {
    switch (key) {
    case KEY_UP:
        ctx_sel = ((ctx_sel ? (ctx_sel - 1u) : (ctx_n - 1u)));
        ctx_dirty = true;
        break;
    case KEY_DOWN:
        ctx_sel = ((((ctx_sel + 1u) < ctx_n) ? (ctx_sel + 1u) : 0u));
        ctx_dirty = true;
        break;
    case KEY_HOME:
    case KEY_PGUP:
        ctx_sel = 0;
        ctx_dirty = true;
        break;
    case KEY_END:
    case KEY_PGDN:
        ctx_sel = ((ctx_n - 1u));
        ctx_dirty = true;
        break;
    case KEY_ENTER: {
        char act[200]; // 操作が一覧を読み直すことがあるので写してから
        snprintf(act, sizeof act, "%s", ctx_item_action(ctx_idx[ctx_sel]));
        ctx_menu = false;
        dirty = true;
        printf("[filer] menu: %s\n", act);
        ctx_run(act);
        break;
    }
    case KEY_ESC:
    case KEY_MENU:
        ctx_menu = false;
        dirty = true;
        break;
    default:
        break;
    }
}

// 一覧のキー（2026-10-18 から修飾キーつきの形 rk で引く。keycode.h の KEY_MOD_*）。1 つのキーに 8 通りを割り当てられる。
// Shift+英字に割り当てが無ければ、修飾キーなしの英字として扱う（UART から大文字で送ったとき・Caps Lock のときも今までどおり）
#define S_(k) ((k) | KEY_MOD_SHIFT)
#define C_(k) ((k) | KEY_MOD_CTRL)
#define A_(k) ((k) | KEY_MOD_ALT)
#define CA_(k) ((k) | KEY_MOD_CTRL | KEY_MOD_ALT)
static void list_key(int rk) {
    // 【2026-11-18 修正】修飾つきの形（Shift+F1 = KEY_F(1)|KEY_MOD_SHIFT = 0x181）を、表の古い形
    // （KEY_SHIFT_F(1) = 0xA1）に直す。α1 ではここが食い違っていて、一覧の Shift+F1〜F12 が効かなかった。
    if (((rk & KEY_MODS) == KEY_MOD_SHIFT)) {
        const int b = KEY_BASE(rk);
        if (((b >= KEY_F(1)) && (b <= KEY_F(12))))
            rk = KEY_SHIFT_F(((b - KEY_F(1)) + 1));
    }
    switch (rk) {
    // ---- カーソル（FD。Home は全マーク、先頭/末尾は Ctrl+Home / End）----
    case KEY_UP:
        wrap_move(-1);
        break; // 端で反対の端へ回る（2026-11-16、ユーザー指示）
    case KEY_DOWN:
        wrap_move(1);
        break;
    case KEY_LEFT:
        plain_move((-(int)LIST_ROWS));
        break;
    case KEY_RIGHT:
        plain_move((int)LIST_ROWS);
        break;
    case KEY_PGUP:
        plain_move((-(int)PAGE));
        break;
    case KEY_PGDN:
        plain_move((int)PAGE);
        break;
    case C_(KEY_HOME):
        plain_move((-(int)view_count()));
        break;
    case KEY_HOME:
        marks_all_key();
        break;
    case S_(KEY_HOME):
        marks_invert_key();
        break;
    case KEY_END:
        plain_move((int)view_count());
        break;
    case C_(KEY_END):
        plain_move((int)view_count());
        break;
    case S_(KEY_UP):
        sel_move(-1);
        break; // 範囲を選ぶ（2026-10-18）
    case S_(KEY_DOWN):
        sel_move(1);
        break;
    case S_(KEY_LEFT):
        sel_move((-(int)LIST_ROWS));
        break;
    case S_(KEY_RIGHT):
        sel_move((int)LIST_ROWS);
        break;
    case S_(KEY_PGUP):
        sel_move((-(int)PAGE));
        break;
    case S_(KEY_PGDN):
        sel_move((int)PAGE);
        break;
    case S_(KEY_END):
        sel_move((int)view_count());
        break;
    case ' ':
        space_key();
        break; // 印を付ける・外す（範囲を選んでいればその範囲に付ける）
    case KEY_TAB:
        tab_key();
        break; // FD の Tab: 印だけ付ける（カーソルは動かさない）
    case KEY_ENTER:
        enter();
        dirty = true;
        break;
    case KEY_MENU:
    case C_(KEY_ENTER):
        open_ctx_menu();
        break; // コンテキストメニュー（2026-11-14）
    case KEY_BS:
        go_up();
        dirty = true;
        break;

    // ---- FD の F1〜F12 ----
    case KEY_F(1):
        if ((!show_help))
            help_page = 0;
        show_only((&show_help));
        break;
    case KEY_F(2):
        enter();
        dirty = true;
        break; // eXec
    case KEY_F(3):
        ask_copy_move(false);
        break; // Copy
    case KEY_F(4):
        ask_delete();
        break; // Delete
    case KEY_F(5):
        start_rename();
        break; // Rename
#if SGNANO_RUBY
    case KEY_F(6):
        open_shell();
        break; // sHell（2026-12-13 ユーザー指示）
#endif
    case KEY_F(7):
        fbop_start(1);
        break; // FB を 0 で消す（2026-11-15 ユーザー指示）
    case KEY_F(8):
        fbop_start(2);
        break; // FB の明るさを 1/2 に（2026-11-15 ユーザー指示）
    case KEY_F(9):
        open_drive_menu();
        break; // Logdsk
    case KEY_F(10):
        if ((!show_usbep))
            usbep_log = 0;
        show_only((&show_usbep));
        break; // USB の EP の一覧と LAN（2026-11-15 ユーザー指示）
    case KEY_F(11):
        open_clock();
        break;
    case KEY_F(12):
        open_sgcalc(NULL);
        break;

    // ---- FD の Shift+F1〜F12 ----
    case KEY_SHIFT_F(1):
        ask_attr();
        break; // Attr
    case KEY_SHIFT_F(2):
        open_identify();
        break; // Info
    case KEY_SHIFT_F(3):
        ask_copy_move(true);
        break; // Move
    case KEY_SHIFT_F(4):
        ask_delete();
        break; // rmDir（今の削除はフォルダも中身ごと）
    case KEY_SHIFT_F(5):
        start_new_dir();
        break; // mKdir
#if SGNANO_RUBY
    case KEY_SHIFT_F(6):
        open_shell();
        break; // sHell
#endif
    case KEY_SHIFT_F(8):
        open_edit();
        break; // Editor
    case KEY_SHIFT_F(9):
        open_text_key(false);
        break; // View
    case KEY_SHIFT_F(10):
        open_sysfsck();
        break; // S: のエラー検査（2026-11-13）
    case KEY_SHIFT_F(11):
        open_tracker_selected();
        break;
    case KEY_SHIFT_F(12):
        ask_reboot();
        break;

    // ---- 既存の Ctrl+F（ファイル操作の近道）----
    case C_(KEY_F(1)):
        start_new_file();
        break;
    case C_(KEY_F(2)):
        start_new_dir();
        break;
    case C_(KEY_F(3)):
        start_rename();
        break;
    case C_(KEY_F(4)):
        ask_attr();
        break;
    case C_(KEY_F(5)):
#if SGNANO_RUBY
        open_repl(); // REPL
#endif
        break;
    case C_(KEY_F(6)):
        ask_copy_move(false);
        break;
    case C_(KEY_F(7)):
        ask_copy_move(true);
        break;
    case C_(KEY_F(8)):
        ask_delete();
        break;
    case C_(KEY_F(9)):
        open_edit();
        break;
    case C_(KEY_F(10)):
#if SGNANO_RUBY
        compile_ruby(); // .rb -> .mrb
#endif
        break;
    case C_(KEY_F(11)):
        split_join_key(false);
        break;
    case C_(KEY_F(12)):
        split_join_key(true);
        break;

    // ---- 画面・道具（Alt+F。FD の F キーとぶつからない。F7 書き込みページ・F8 EP 一覧は 2026-11-15 に外した）----
    case A_(KEY_F(1)):
        if ((!show_attr))
            attr_page = 0;
        show_only((&show_attr));
        break;
    case A_(KEY_F(2)):
        vga_set_fb_visible((!vga_fb_visible()));
        break;
    case A_(KEY_F(3)):
        text_enable((!text_enabled()));
        break;
    case A_(KEY_F(4)):
        show_only((&show_edid));
        break;
#if SGNANO_RUBY
    case A_(KEY_F(5)):
        shot_key();
        break;
    case A_(KEY_F(9)):
        zm_receive_key();
        break;
    case A_(KEY_F(10)):
        zm_send_key();
        break;
#endif
    case A_(KEY_F(6)):
        fb_page_key();
        break;
    case A_(KEY_F(11)):
        split_join_key(false);
        break;
    case A_(KEY_F(12)):
        split_join_key(true);
        break;

    // ---- Ctrl+Alt+F（空きキーへ移した機能）----
    case C_(A_(KEY_F(2))):
        fbop_start(1);
        break; // FB 消去
    case C_(A_(KEY_F(3))):
        fbop_start(2);
        break; // FB 減光
    case C_(A_(KEY_F(5))):
        reload_key();
        break; // 再読込
#if SGNANO_RUBY
    case C_(A_(KEY_F(6))):
        open_python_repl();
        break; // Python REPL
#endif
    case C_(A_(KEY_F(7))):
        open_text_key(true);
        break; // 16 進表示
    case C_(A_(KEY_F(8))):
        render_wav_key();
        break; // WAV 書き出し
    case C_(A_(KEY_F(9))):
        open_license();
        break; // フォント ROM のライセンス
    case C_(A_(KEY_F(10))):
        open_adc();
        break; // ADC 入力
    case A_(KEY_F(8)):
        open_settings();
        break; // 設定（2026-11-16 ユーザー指示で Ctrl+Alt+F11 から移した）
    case C_(A_(KEY_DEL)):
        ask_reboot();
        break; // Ctrl+Alt+Del

    // ---- FD の文字キー ----
    case 'a':
        ask_attr();
        break;
    case 'c':
        ask_copy_move(false);
        break;
    case 'd':
        ask_delete();
        break;
    case 'e':
        open_edit();
        break;
#if SGNANO_RUBY
    case 'h':
        open_shell();
        break;
#endif
    case 'i':
        open_identify();
        break;
    case 'j':
        eject_key();
        break;
    case 'k':
        start_new_dir();
        break;
    case 'l':
        open_drive_menu();
        break;
    case 'm':
        ask_copy_move(true);
        break;
    case 'n':
        start_new_file();
        break;
    case 'r':
        start_rename();
        break;
    case 'v':
        open_text_key(false);
        break;
    case 'x':
        enter();
        dirty = true;
        break;
    case KEY_DEL:
        ask_delete();
        break;

    // ---- 修飾キー+文字だけの機能にも F キーを用意 ----
    case C_('r'):
        reload_key();
        break; // Ctrl+R
    case S_('v'):
        open_text_key(true);
        break; // Shift+V（16 進）
#if SGNANO_RUBY
    case A_('r'):
        zm_receive_key();
        break;
    case A_('s'):
        zm_send_key();
        break;
    case A_('m'):
        compile_ruby();
        break;
    case A_('i'):
        open_repl();
        break;
    case A_('p'):
        open_python_repl();
        break;
#endif
    default:
        if (((((rk & KEY_MODS) == KEY_MOD_SHIFT) && (KEY_BASE(rk) >= 'a')) &&
             (KEY_BASE(rk) <= 'z')))
            list_key(KEY_BASE(rk));
        break;
    }
}

// key = 今までの形（窓・ビュアー・エディタ・Ruby へ）、rich = 修飾キーつきの形（一覧のキーの表。0 なら key から）
bool filer_key(int key, int rich) {
#if SGNANO_RUBY
    // 画面の写し（2026-10-29 / 2026-11-27）: ファイラー・ビュアー・エディタ・SGX・3 言語すべてで Alt+PrintScreen / Alt+F5
    {
        const int rk_top = ((rich ? rich : key));
        if (((rk_top == A_(KEY_PRINT_SCREEN)) || (rk_top == A_(KEY_F(5))))) {
            shot_key();
            return false;
        }
    }
    if ((fshot_active() && (!filer_language_active())))
        return false; // ファイラー上の進捗窓表示中だけキーを抑止
#endif
    // MicroPython の REPL / .py（2026-10-30）。シェルの背景の仕事として走っている Python にはキーを渡さない
    // （シェルが前景の子を待っていないときは、キーはシェルのもの。2026-11-06: 背景の Python の間、シェルにキーが届かなかった）
    if (py_has_fg_target()) {
        py_key(key);
        return false;
    }
    if (((msg_box && msg[0]) && (!msg_on_b3()))) {
        msg[0] = 0;
        dirty = true;
    } // 何かキーで知らせの窓を消す（キーはそのまま効かせる。2026-10-24）
    if ((b3_note[0] && (view == VIEW_NONE))) {
        b3_note[0] = 0;
        msg_dirty = true;
    } // 29 行目の覚え書きも
    if (ftree_active()) {
        ftree_key(key);
        return false;
    } // コピー・移動の行き先を選んでいる（2026-10-18）
    if (fjob_active()) {
        fjob_key(key);
        return false;
    } // まとめてのコピー・移動
    if (frender_active()) {
        (void)frender_key(key);
        return false;
    } // WAV 書き出し（Alt+F8、2026-11-09）
    if (farc_active()) {
        (void)farc_key(key);
        return false;
    } // 書庫の窓（2026-11-17）
    if (fvgm_active()) {
        (void)fvgm_key(key);
        return false;
    } // VGM プレイヤー（内蔵、2026-11-09）
    if (fsmf_active()) {
        fsmf_key(key);
        return false;
    } // SMF プレイヤー（2026-10-18）: 開いている間はキーを全部取る
    if (ctx_menu) {
        ctx_key(key);
        return false;
    } // コンテキストメニュー: 開いている間はキーを全部取る
    // IME の変換中だけ、Shift+← / → を修飾つきの形で渡す（候補の窓で文節の区切りを動かす。2026-11-15）。
    // エディタ・名前の欄・ビュアーの検索へは修飾を落とした形を渡しているので、これが無いとただの ← / → になった
    if ((ime_converting() && ((rich == (KEY_MOD_SHIFT | KEY_LEFT)) ||
                              (rich == (KEY_MOD_SHIFT | KEY_RIGHT)))))
        key = rich;
    // エディタへは Ctrl・Alt つきのファンクションキーも修飾つきの形で（2026-11-15。落とすと Ctrl+F2 が F2 = 保存になる）
    if (((((view == VIEW_EDIT) && (rich & (KEY_MOD_CTRL | KEY_MOD_ALT))) &&
          (KEY_BASE(rich) >= KEY_F(1))) &&
         (KEY_BASE(rich) <= KEY_F(12))))
        key = rich;
    if ((modal_key(key) || view_key(key)))
        return false;
    // 一覧では F1〜F12 をすべて FD の表へ（2026-11-12）。ビュアー（画像など）は
    // これまでどおり overlay_key の F1 / F2 / F3 / F6 / F7 を使う。
    {
        const int rk = ((rich ? rich : key));
        const int kb = KEY_BASE(rk);
        const bool fkey =
            ((((kb >= KEY_F(1)) && (kb <= KEY_F(12))) ||
              ((kb >= KEY_SHIFT_F(1)) && (kb <= KEY_SHIFT_F(12)))));
        if (((((view == VIEW_NONE) && (!name_input)) && (!drive_menu)) &&
             fkey)) {
            list_key(rk);
            return false;
        }
    }
    if (overlay_key(key))
        return false;
    list_key((rich ? rich : key));
    return false;
}
// ---- キーここまで（scripts/make_keysheet.py が読む範囲の終わり）----

// ---- アプリ時間（2026-10-17 に段ごとの関数に分けた。順はそのまま）----
static void cd_app_time(
    void) { // CD の再生: 終わったら一覧へ、鳴っている間はスペクトログラムを送る
    if ((view != VIEW_CDPLAY))
        return;
    uint32_t a, b, c;
    bool d;
    if ((!usbufi_play_status((&a), (&b), (&d), (&c)))) {
        cd_mode7_stop();
        view = VIEW_NONE;
        dirty = true;
        char m[64];
        snprintf(m, sizeof m, "[filer] CD: end of track, audio underruns %lu",
                 (unsigned long)audio_stream_underruns);
        fio_log(m);
        return;
    }
    if (cd_mode7) {
        if ((!fcdviz_task_ready())) { // タスクが作れなかったときだけ、ここで足す（2026-10-30）
            int16_t pcm[256 * 2];
            const unsigned n = usbufi_play_tap(pcm, 256);
            if (n)
                fcdviz_push(pcm, n);
        }
        static unsigned tick;
        if (((((++tick) % 10u) == 0) && (!cd_help)))
            draw_cd_screen(); // 凡例を出している間は描かない（凡例の上に書いて取り合った。2026-11-28）
    }
}

static void usbep_app_time(
    void) { // USB の EP の一覧（F10）は 0.5 秒ごとに描き直す（機器の着脱が見える）。ログにも 1 行ずつ
    if ((!show_usbep))
        return;
    static uint32_t last;
    const uint32_t now = time_us_32();
    if (((now - last) > 500000u)) {
        last = now;
        usbep_dirty = true;
    }
    for (; (usbep_log < 15u); (usbep_log++)) {
        char l[160] = "[filer] usb ";
        usbdiag_int_ep_line(usbep_log, (l + 12), (sizeof l - 12u));
        if (strstr(l, "(free)"))
            continue;
        fio_log(l);
        usbep_log++;
        break;
    }
    if ((usbep_log == 15u)) { // 最後に LAN の状態も
        char l[160] = "[filer] ";
        if (ecm_status((l + 8), (sizeof l - 8u)))
            fio_log(l);
        usbep_log = 16u;
    }
}

// 長い仕事（コピー・ZMODEM）の結果を知らせる。relist なら一覧を読み直す
static void job_done(const char *t, bool relist) {
    set_msg(t);
    char l[TEXT_COLS + 24];
    snprintf(l, sizeof l, "[filer] %s", t);
    fio_log(l);
    if (relist) {
        remember_cursor();
        want_list = true;
    }
}
static void jobs_app_time(void) {
    fcopy_app_time(); // コピー（2026-10-09。1 つずつの結果は fjob が受け取る）
    bool ok;
    char t[TEXT_COLS + 1];
    ftree_app_time(); // 行き先の木を読む（2026-10-18）
    if (ftree_take_dirty())
        dirty = true;
    {
        int pk;
        char dp[256];
        if (ftree_result((&pk), dp, sizeof dp)) {
            dirty = true;
            start_job(pk, dp);
        }
    }
    fjob_app_time();
    if (fjob_take_dirty())
        dirty = true;
    if (fjob_closed()) {
        dirty = true;
        remember_cursor();
        want_list = true;
    } // 閉じた: 一覧を読み直す
    frender_app_time();
    if (frender_take_dirty())
        dirty = true;       // 書き出しの進みが変わった
    if (frender_closed()) { // WAV 書き出しの窓を閉じた
        dirty = true;
        remember_cursor();
        want_list = true;
        char rt[TEXT_COLS + 1];
        if (frender_result(rt, sizeof rt)) {
            snprintf(b3_note, sizeof b3_note, "%s", rt);
            msg_dirty = true;
        } // 29 行目に合計
    }
    farc_app_time();
    if (farc_take_dirty())
        dirty = true;
    if (farc_closed()) { // 書庫の窓を閉じた・展開し終えた: 一覧を読み直す
        dirty = true;
        remember_cursor();
        want_list = true;
        char at[TEXT_COLS + 1];
        if (farc_result(at, sizeof at)) {
            snprintf(b3_note, sizeof b3_note, "%s", at);
            msg_dirty = true;
        }
    }
    if (redraw_req) {
        redraw_req = false;
        dirty = true;
    } // コンパクションで一覧が動いた（読み直さない）
    if ((relist_req && (!fl.busy))) {
        relist_req = false;
        dirty = true;
        remember_cursor();
        want_list = true;
    } // 遠隔コマンドで中身が変わった
    fsplit_app_time(); // 分割と結合（2026-10-24）: 進みを知らせの行に、終わったら一覧を読み直す
    {
        bool sok;
        char st[TEXT_COLS + 1];
        if (fsplit_result((&sok), st, sizeof st)) {
            job_done(st, true);
            dirty = true;
        } else if (fsplit_active()) {
            static unsigned tick;
            if ((((++tick) % 15u) == 0)) {
                uint32_t a, b;
                fsplit_progress((&a), (&b));
                snprintf(msg, sizeof msg, "%s: %lu / %lu KB",
                         (fsplit_is_join() ? "join" : "split"),
                         (unsigned long)(a / 1024u),
                         (unsigned long)(b / 1024u));
                msg_touch();
            }
        }
    }
    fsmf_app_time(); // SMF プレイヤー（2026-10-18）: 経過は自分で描き直す（一覧は描き直さない）
    if (fsmf_closed()) {
        dirty = true;
        if (smf_relist) {
            smf_relist = false;
            want_list = true;
        }
        // 一覧の置き場を返して開いた（2026-11-01）
    } else if (((fsmf_take_dirty() && (!dirty)) &&
                (video_app_us_left() >= 400u)))
        fsmf_draw();
    fvgm_app_time(); // VGM プレイヤー（内蔵、2026-11-09）
    if (fvgm_closed()) {
        dirty = true;
        if (vgm_relist) {
            vgm_relist = false;
            want_list = true;
        }
    } else if (((fvgm_take_dirty() && (!dirty)) &&
                (video_app_us_left() >= 400u)))
        fvgm_draw();
#if SGNANO_RUBY
    fshot_app_time(); // FB を PNG で保存（2026-10-18）: 組み立て・進みの窓
    {
        bool sok;
        char st[TEXT_COLS + 1];
        if (fshot_result((&sok), st, sizeof st)) {
            job_done(st, sok);
            dirty = true;
        }
    }
    if (((fshot_take_dirty() && (!dirty)) && (video_app_us_left() >= 400u)))
        fshot_draw();
#endif
#if SGNANO_RUBY
    bool rcv; // ZMODEM（2026-10-16）: 受け取ったら一覧を読み直す
    if (fzm_result((&ok), (&rcv), t, sizeof t))
        job_done(t, rcv);
    else if (fzm_active()) {
        static unsigned tick;
        if ((((++tick) % 15u) == 0)) {
            fzm_status(msg, sizeof msg);
            msg_touch();
        }
    }
#endif
}

// 一覧の代わりに出している画面の受け持ち。その画面がまだ続くなら true（このフレームはここまで）。閉じたらファイラーを描き直す
static bool views_app_time(void) {
    switch (view) {
    case VIEW_TEXT:
        if (ftext_app_time())
            return true;
        view = VIEW_NONE;
        dirty = true;
        break; // ビュアーがテキスト面を持つ
    case VIEW_ATA:
        if (fata_app_time())
            return true;
        view = VIEW_NONE;
        dirty = true;
        break;
    case VIEW_ADC:
        if (fadc_app_time())
            return true;
        view = VIEW_NONE;
        dirty = true;
        break;
    case VIEW_CLOCK:
        if (fclock_app_time())
            return true;
        view = VIEW_NONE;
        dirty = true;
        text_enable(true);
        break;
    case VIEW_EDIT: // 閉じた: 一覧を読み直す（大きさが変わっている。カーソルは開いたファイルへ）
        if (fedit_app_time())
            return true;
        view = VIEW_NONE;
        dirty = true;
        want_list = true;
        relist_after_view = false;
        break;
#if SGNANO_RUBY
    case VIEW_RUBY: // シェル・言語は監督タスクが回す（2026-11-03）
        return true;
#endif
    default:
        break;
    }
    return false;
}

#if SGNANO_RUBY
bool filer_language_active(void) {
    return ((view == VIEW_RUBY));
}

// シェル・言語の画面（ファイラータスクが止まっている間、監督タスクが毎フレーム呼ぶ）。
// true = まだ動いている。false = 終わった（view を戻した。監督タスクがファイラーを起動する）。
bool filer_language_app_time(void) {
    if ((view != VIEW_RUBY))
        return false;
    // SGX・3 言語の実行中でもスクリーンショットをバックグラウンドで進める（2026-11-27）
    shot_request_app_time();
    fshot_app_time();
    {
        bool sok;
        char st[TEXT_COLS + 1];
        if (fshot_result((&sok), st, sizeof st))
            printf("[filer] %s\n", st);
    }
    if (py_active()) { // シェルの子の Python（画面はシェルが持つ。2026-11-02）
        py_machine_app_time();
        if (py_app_time())
            return true;
        if (((!py_active()) && (!py_child_mode()))) {
            view = VIEW_NONE;
            filer_enter();
            text_clear(TATTR_CLEAR);
            return false;
        }
    }
    if (rb_app_time())
        return true;
    view = VIEW_NONE;
    dirty = true;
    text_clear(TATTR_CLEAR);
    if ((!rb_take_timing_note(b3_note, sizeof b3_note)))
        b3_note[0] = 0; // .sgx がそのまま戻った: 実行の時間を 29 行目に
    relist_back(); // .mrb を書き出した・対応表のプログラムが終わった: 一覧を読み直す
    // シェルの tracker コマンド: シェルを終えて、ここから tracker を開く（2026-11-04、ABI 3.4）。
    // シェルの中で SGX の子を走らせると画面が混ざるので、実績のあるファイラーの道を使う。
    char trk[260];
    if (sgx_take_tracker_request(trk, sizeof trk)) {
        open_tracker((trk[0] ? trk : NULL));
        return (
            (view ==
             VIEW_RUBY)); // 開けたら言語の画面のまま（ファイラーを起こさない）
    }
    return false;
}
#else
bool filer_language_active(void) {
    return false;
}
bool filer_language_app_time(void) {
    return false;
}
#endif

static void list_app_time(void) { // CD の TOC、読み直しの頼み、一覧の取り込み
    if (fzm_active())
        return; // ZMODEM の間は USB の読み出しを増やさない（2026-10-29）
    if (((((cur >= 0) && (drives[cur].kind == DRV_CD)) && drives[cur].ready) &&
         (!toc_n))) {
        toc_n = usbufi_toc(drives[cur].idx, toc_start,
                           toc_audio); // TOC はドライブが自分で読む
        if (toc_n) {
            if (cd_is_data())
                want_list = true;
            else
                list_valid = true;
            dirty = true;
        }
    }
    if ((list_retry_at && ((int32_t)(to_ms_since_boot(get_absolute_time()) -
                                     list_retry_at) >= 0))) {
        list_retry_at = 0;
        want_list = true;
    }
    if (want_list)
        request_list();
    if ((fl.done && fl.sorted))
        list_arrived();
}

// 描き直す: 全体（アプリ時間の残りが足りなければ次のフレーム）、知らせの行だけ、カーソルの移動なら 2 項目と見出しだけ
static void draw_app_time(void) {
    static uint32_t
        dirty_since_ms; // 「全体を描く」が実行できずに待ち始めた時刻（2026-11-05、新しいハブ対策）
    if ((!dirty))
        dirty_since_ms = 0;
    { // 修飾キーを押した・離した: ファンクションキーの表示を切り替える（2026-10-17。Ctrl・Alt も 2026-10-18）
        const unsigned m =
            chrome_mods(); // USB キーボードだけ（UART では分からない）
        // 【2026-11-05】全体を描き直すとアプリ時間待ちで 1 秒近く止まる。27・28 行目だけを描き直す。
        if ((m != fkey_mods)) {
            fkey_mods = m;
            if ((view == VIEW_NONE))
                fkey_dirty = true;
        }
    }
#if MSG_SHOW_MS
    if (((((msg[0] && (!msg_on_b3())) && (!fpng_active())) &&
          (!fsplit_active())) // 知らせの窓は MSG_SHOW_MS で消す（進みの知らせは書き直すたびに延びる）
         && ((uint32_t)(to_ms_since_boot(get_absolute_time()) - msg_ms) >=
             MSG_SHOW_MS))) {
        msg[0] = 0;
        dirty = true;
    }
#endif
    if (((view == VIEW_NONE) &&
         (!dirty))) { // 見出しの 5 行目の時刻: 分が変わったら描き直す
        rtc_tm_t t;
        uint32_t us;
        if (((rtc_local((&t), (&us)) ? t.min : -1) != head_minute))
            dirty = true;
    }
    // 【2026-11-05】ドライブの一覧（L）の開く・上下は、窓の中だけを描き直す。全体を描き直す道は
    // アプリ時間が FULL_DRAW_US に届くまで待つので、LAN がアプリ時間を食う構成では 1 秒近く止まって見えた。
    // put_cell は変わったセルにだけ印を付けるので、上下のときは 2 行ぶんだけが展開される。
    if (((drive_menu && drive_dirty) && (video_app_us_left() >= 400u))) {
        drive_dirty = false;
        draw_drive_menu();
        return;
    }
    if ((((ctx_menu && ctx_dirty) && (!dirty)) &&
         (video_app_us_left() >= 400u))) { // コンテキストメニューの上下も窓だけ
        ctx_dirty = false;
        draw_ctx_menu();
        return;
    }
    // 【2026-11-05】修飾キー（Shift / Ctrl / Alt）の表示も同じ。ファンクションキーの 27・28 行目だけを描き直す。
    // EDID（Shift+F4）は 27 行目まで覆うので、その間は描かない（閉じたときの全体描画で追いつく）。
    if ((((fkey_dirty && (view == VIEW_NONE)) && (!show_edid)) &&
         (video_app_us_left() >= 400u))) {
        fkey_dirty = false;
        draw_fkeys();
        {
            const uint32_t l = video_app_us_left();
            kbd_trace_mark(4, (uint8_t)fkey_mods,
                           (uint8_t)(((l / 10u) > 255u) ? 255u : (l / 10u)));
        }
        return;
    }
    if ((dirty && (view == VIEW_IMAGE))) { /* 知らせの行だけ下で更新する */
    } else if (dirty) {
        const uint32_t now = to_ms_since_boot(get_absolute_time());
        if ((!dirty_since_ms))
            dirty_since_ms = ((now ? now : 1u));
        // 新しいハブ（1A40:0101 + ASIX LAN）では LAN/USB がアプリ時間を食い、残りが毎フレーム
        // FULL_DRAW_US 未満になって全体を描けないまま画面が固まった（2026-11-05 実機）。
        // 1 秒以上描けていないなら、アプリ時間が足りなくても描く。
        if (((video_app_us_left() < FULL_DRAW_US) &&
             ((uint32_t)(now - dirty_since_ms) < 1000u)))
            return;
        dirty_since_ms = 0;
        dirty = false;
        part_a = ((part_b = -1));
        draw();
        return;
    }
    // 重ねる窓だけの更新は、全体を消さずにその窓を描き直す（EP 一覧の 0.5 秒ごとの更新・設定の上下でちらつかない）
    if ((((show_usbep && usbep_dirty) && (!dirty)) &&
         (video_app_us_left() >= 400u))) {
        usbep_dirty = false;
        draw_usbep();
        return;
    }
    if ((((settings_menu && settings_dirty) && (!dirty)) &&
         (video_app_us_left() >= 400u))) {
        settings_dirty = false;
        draw_settings();
        return;
    }
    if (msg_dirty) { // 知らせの行（ZMODEM）か知らせの窓だけ
        msg_dirty = false;
        if ((((!msg_on_b3()) && (!msg_box)) && (view != VIEW_IMAGE)))
            dirty = true; // 窓を初めて出す: 下を描いてから（次のフレーム）
        else {
            draw_line28();
            if (((!name_input) && (!del_confirm)))
                draw_msg_box();
        }
    }
    // 見出しの 2〜5 行目に重なる窓（EDID・EP の一覧・属性の見本）や、確かめ・名前の窓を出している間は、2 項目だけ描かずに全体を描き直す
    const bool overlay =
        ((((((((show_attr || show_edid) || show_usbep) || attr_menu) ||
             reboot_menu) ||
            fsck_menu) ||
           del_confirm) ||
          name_input));
    if (((part_a >= 0) && overlay)) {
        dirty = true;
        part_a = ((part_b = -1));
        return;
    }
    if (((((part_a >= 0) && (cur >= 0)) && (!drive_menu)) &&
         (!show_help))) { // カーソルの移動: 2項目だけ
        const unsigned items[2] = {(unsigned)part_a, (unsigned)part_b};
        for (unsigned j = 0; (j < 2); (j++)) {
            const unsigned k = ((items[j] - top));
            if (((items[j] >= top) && (k < PAGE)))
                draw_item(items[j], ((k / LIST_ROWS) * COL_W),
                          (LIST_TOP + (k % LIST_ROWS)));
        }
        draw_header(); // 見出しのフルパスはカーソルの項目の名前まで（2026-10-17）。2〜5 行目に属性と日時（2026-10-24）
        if (msg_box)
            draw_msg_box(); // 知らせの窓は一覧の上に
        log_state();
        {
            const uint32_t l = video_app_us_left();
            kbd_trace_mark(5, (uint8_t)part_a,
                           (uint8_t)(((l / 10u) > 255u) ? 255u : (l / 10u)));
        }
    } else if ((part_a >= 0))
        dirty = true;
    part_a = ((part_b = -1));
}

// どのタスクからでも回す全体の仕事（S: の空き・画像・CD・USB・一覧の取り込み）。
// 2026-11-03: ファイラーを別タスクにしたので、アプリの監督タスクが毎フレーム呼ぶ。
void filer_global_time(void) {
    static uint32_t sys_free_at;
    const uint32_t now_us = time_us_32();
    if (((now_us - sys_free_at) >=
         1000000u)) { // S: だけ空きを数える（2026-11-02。USB はコピーのときに数える）
        sys_free_at = now_us;
        if (sysdisk_ready()) {
            sys_free_cache = sysdisk_free_bytes();
            sys_free_ok = true;
        } else
            sys_free_ok = false;
    }
    sgremote_app_time();
#if SGNANO_RUBY
    shot_request_app_time();
#endif
    const bool lang_changed = fstr_take_changed();
    if (lang_changed) {
        dirty = true;
        if ((!held))
            text_clear(TATTR_CLEAR);
    } // 言語が替わった: 全体を描き直す（2026-10-25）。バナーの間は消さない（2026-10-29）
    if (settings_lang_busy) { // 設定の言語切り替え（2026-11-17）
        if (lang_changed) {
            settings_lang_busy = false;
            settings_menu = true;
            settings_level = 0; // 切り替わったら設定の初段へ
            settings_sync();
            settings_dirty = true;
            dirty = true;
        } else if (
            ((!fstr_working()) &&
             (!fstr_want()))) { // 読み終わって替わらなかった: 一覧へ戻して知らせる
            settings_lang_busy = false;
            settings_menu = true;
            settings_level = 1;
            settings_sync();
            settings_dirty = true;
            dirty = true;
            char m[96];
            snprintf(
                m, sizeof m, "language: %s",
                (fstr_last_error() ? fstr_last_error() : "could not read"));
            set_msg(m);
        }
    }
    if ((fstr_take_scanned() && settings_menu)) { // 設定の窓: 言語を集め直した
        set_n = fstr_langs(set_langs, FSTR_LANGS);
        if ((settings_level == 1))
            settings_sync();
        dirty = true;
    }
    fpng_app_time(); // 画像の行を FB へ（PSRAM へ書くのはアプリ時間だけ）
    usbufi_play_app_time(); // CD の音（PSRAM の先読みへ写す・取り出すのはアプリ時間だけ）
    cd_app_time();
    if (fpng_active()) { // 進み具合（10 フレームに1回、知らせの行だけ）
        static unsigned tick;
        if ((((++tick) % 10u) == 0)) {
            fpng_status(msg, sizeof msg);
            msg_touch();
        }
    } else if ((relist_after_view && (view == VIEW_NONE)))
        relist_back();
    fbop_step(); // FB を消す・暗くする（少しずつ）
    usbep_app_time();
    fs_poll(); // exFAT・NTFS: 届いた読み出しを片付け、開く・一覧・ストリームを進める
    if (fio_wr_done)
        write_finished();
    jobs_app_time();
    if (fdel_active())
        fdel_app_time(); // 削除（複数・フォルダの中身ごと）
    {
        char text[TEXT_COLS + 1];
        if (fdel_result(NULL, text, sizeof text)) {
            fio_wr_busy = false;
            if (fb_was_visible)
                vga_set_fb_visible(true);
            set_msg(text);
            char l[TEXT_COLS + 24];
            snprintf(l, sizeof l, "[filer] %s", text);
            fio_log(l);
            sel_anchor = -1;
            marks_clear();
            select_idx = cursor;
            snprintf(select_after, sizeof select_after, "%.120s", name_buf);
            want_list = true;
            dirty = true;
        }
    }
    usbpart_poll((
        ((((((!fl.busy) && (!fsrc_busy())) && (!fload_active())) &&
           (!fata_active())) &&
          (!fio_wr_busy)) &&
         (!fzm_active())) &&
        (!ftree_active()))); // USB ストレージの区画を調べる（ZMODEM・コピー先の木の間は待つ）
    if (((!fata_active()) && (!fzm_active())))
        usbserial_poll(); // 機器のシリアル番号（ドライブ文字の固定。2026-11-16）
    time_prompt_poll();   // NTP で合わなければ時刻を合わせる窓（2026-11-16）
    scan_drives();
}

// ファイラーが動いている間の画面（ファイラータスクから app-time に呼ぶ）。
void filer_app_time(void) {
    // RGB555 の FB を表示している間は、FB の取得の間 core1 を待たせる（2026-11-04）。
    // Ruby/SGX/Python はこれを立てているが、ファイラーだけ立てていなかった。ファイラーは
    // core1 で PSRAM（PS やスタック）に触るので、取得と重なると display DMA が FIFO を
    // 埋められず fifo_stall（画面の同期の揺れ）になる。FB は表示したまま。
    render_park_on = true;
    if (views_app_time())
        return;
    list_app_time();
    // 画像を開いている間は全体を描き直さない（テキスト面は隠している）。【2026-10-10】描き直すと下書きの置き場（14.4KB）を
    // PNG の読み込みの最中に取り直し、空きを分断して大きい画像（幅 2688）の解読の作業領域（75KB）が取れず、真っ黒になった。
    // 閉じたら close_view が描き直す
    if (held)
        return; // 起動時のバナーの間は描かない（filer_hold）
    draw_app_time();
}
