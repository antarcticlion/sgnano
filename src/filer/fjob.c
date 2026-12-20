// ファイラーのまとめてのコピー・移動（2026-10-18、ユーザー指示）。
//
// 選んだ項目（ファイルとフォルダ）を、行き先のフォルダへまとめて写す・移す。フォルダは中身ごと再帰的に。段取り:
//   1. 読む（J_SCAN）: 選んだ項目を並べ、フォルダの一覧を順に読んで中身を後ろへ足していく（幅優先）。親のフォルダはいつも子より前に来るので、
//      この順で作ればよく、移動のあと元のフォルダを消すときは逆の順で消せる。合計の大きさと数も数える
//   2. 空きを確かめる（J_SPACE）: 行き先の空き（usbfat_free / fs_free）が合計の大きさに足りなければ、続けるかを聞く（J_ASK）
//   3. 写す（J_RUN）: フォルダを作り（もうあればそのまま使う）、ファイルを 1 つずつ fcopy で写す（元の属性と日時が残る）。
//      移動のときは、写せたファイルから元を消す。失敗したらそこで止める
//   4. 元のフォルダを消す（J_RMDIR、移動のとき）: 深い順に
//   5. 終わり（J_END）: 窓に「終了しました」（か、止めた・失敗の理由）を出し、キーで閉じる
// 処理中はプログレスバー（合計の大きさに対する進み・何個目か・いまのファイル）。ESC で止める（写している途中のファイルは打ち切る）。
// 【置き場】項目の並び（ENT_MAX 個とパスの置き場）は PSRAM（アプリ時間にだけ書く）。一覧の受け場は SRAM（FAT の一覧は USB の完了の中で書く）。
// 完了の受け口だけ SRAM、ほかはフラッシュ（アプリ時間だけ）。
#include "filer/fstr.h"
#include "filer/fjob.h"
#include "filer/fcopy.h"
#include "filer/fview.h"
#include "filer/filer_int.h" // fio_log（画面を見られないとき・試験の手順のため）
#include "filer/filer.h"     // filer_frame（2026-10-29）
#include "fs/fs_int.h"
#include "input/keycode.h"
#include "input/usbfat.h"
#include "mem/appmem.h"
#include "pico.h"        // __not_in_flash_func
#include "pico/stdlib.h" // to_ms_since_boot（やり直しの待ち）
#include "video/text.h"
#include "video/vga.h" // vga_set_fb_visible（処理の間 FB を隠す）
#include "filer/fja.h" // 止まった理由を日本語に（2026-10-24）

#include <stdio.h>
#include <string.h>
#include "app/strclip.h" // 切れてよい snprintf（2026-11-28、-Wformat-truncation）

#define ENT_MAX 4096u
#define POOL_BYTES (512u * 1024u)
#define LIST_MAX 512u
#define LIST_POOL (24u * 1024u)
#define PATH_BYTES 512u

#define C_BOX TATTR(15, 1)
#define C_BAR_ON TATTR(0, 13)
#define C_BAR_OFF TATTR(7, 0)
#define C_WARN TATTR(14, 1)
#define BOX_X 4u
#define BOX_Y 9u
#define BOX_W 72u
#define BOX_H 11u
#define BAR_W 64u

enum { J_SCAN, J_SPACE, J_ASK, J_RUN, J_RMDIR, J_END };
enum { S_IDLE, S_WAIT }; // 段の中の「始めた・待っている」
#define JOB_RETRY_MAX 4u // 同じファイルのやり直しの上限（2026-11-08）

typedef struct {
    uint32_t path_off, size, mtime, ctime;
    uint8_t attr, dir, listed, pad;
} ent_t;

typedef struct {
    bool move, same, cancel, closed, ok;
    bool fb_was; // 始めたとき FB を見せていたか（閉じるとき戻す）
    int st, sub;
    fjob_src_t src;
    ftree_drive_t dst;
    char src_dir[PATH_BYTES], dst_dir[PATH_BYTES];
    ent_t *ents; // PSRAM
    char *pool;  // PSRAM
    unsigned n, pool_used, i;
    unsigned top_n; // 最初に選んだ項目の数（元の表示に使う）
    uint64_t total, done_bytes, free_bytes;
    unsigned files, dirs, files_done;
    usbfat_list_t lst; // 受け場（SRAM）
    fsvol_t *dvol;
    bool dvol_ours;
    char cur[96]; // いま写しているもの（表示）
    char result[96];
    bool dirty;
    bool truncated;
    uint8_t retry; // 同じファイルのやり直しの回数（2026-11-08）
    bool retry_wait;
    uint32_t retry_at;
} job_t;
static job_t *J;
volatile uint32_t
    fjob_free_limit_kb; // 切り分け用（SWD から書く）: 0 でなければ、行き先の空きをこの KB までと見る（空きが足りないダイアログの試し）

static volatile bool op_done, op_ok;
static const char *volatile op_why;
static void __not_in_flash_func(op_cb)(bool ok, const char *why) {
    op_ok = ok;
    op_why = why;
    op_done = true;
} // USB の完了の中から（SRAM）

bool fjob_active(void) {
    return ((J != NULL));
}
bool fjob_copying(void) {
    return ((J && (J->st != J_END)));
}
bool fjob_take_dirty(void) {
    if (((!J) || (!J->dirty)))
        return false;
    J->dirty = false;
    return true;
}

static const char *ent_path(unsigned i) {
    return ((J->pool + J->ents[i].path_off));
}
static void join(char *out, unsigned n, const char *a, const char *b) {
    snprintf_clip(out, n, "%s%s%s", a, ((a[0] && b[0]) ? "/" : ""), b);
}

static bool add_ent(const char *rel, uint32_t size, uint8_t attr,
                    uint32_t mtime, uint32_t ctime) {
    const unsigned l = (unsigned)strlen(rel);
    if (((J->n >= ENT_MAX) || (((J->pool_used + l) + 1u) > POOL_BYTES))) {
        J->truncated = true;
        return false;
    }
    memcpy((J->pool + J->pool_used), rel, (l + 1u));
    ent_t *e = (&J->ents[(J->n++)]);
    e->path_off = J->pool_used;
    e->size = size;
    e->mtime = mtime;
    e->ctime = ctime;
    e->attr = attr;
    e->dir = (((attr & USBFAT_ATTR_DIR) ? 1u : 0u));
    e->listed = 0;
    J->pool_used += ((l + 1u));
    if (e->dir)
        J->dirs++;
    else {
        J->files++;
        J->total += size;
    }
    return true;
}

static void finish(bool ok, const char *text) {
    J->ok = ok;
    // 行き先の exFAT・NTFS のボリュームは、結果の窓を閉じるまで待たずに返す（SRAM 約 6KB。2026-11-09:
    // 結果の窓が開いている間に FAT の名前の作業場 2.3KB が取れず、次の ZPUT が失敗した）
    if (((J->dvol_ours && J->dvol) && (!fs_busy(J->dvol)))) {
        fs_close(J->dvol);
        J->dvol = NULL;
        J->dvol_ours = false;
    }
    snprintf_clip(J->result, sizeof J->result, "%s", (text ? text : ""));
    char l[160];
    snprintf_clip(
        l, sizeof l, "[filer] %s: %s, %u of %u files, %u folders, %lu KB%s%s",
        (J->move ? "move" : "copy"), (ok ? "done" : "stopped"), J->files_done,
        J->files, J->dirs, (unsigned long)(J->total / 1024u),
        (text ? " -- " : ""), (text ? text : ""));
    fio_log(l);
    J->st = J_END;
    J->sub = S_IDLE;
    J->dirty = true;
}

// 行き先を usbfat の向き先にする（FAT・フロッピー）
static void dst_select(void) {
    if ((J->dst.kind == FCOPY_DST_FDD))
        usbfat_use_floppy(true);
    else {
        usbfat_use_floppy(false);
        usbfat_use_msc(J->dst.idx);
        usbfat_use_part_lba(J->dst.plba);
    }
}

bool fjob_start(bool move, const fjob_src_t *src, const char *src_dir,
                const fjob_item_t *items, unsigned n, const ftree_drive_t *dst,
                const char *dst_dir, bool same_drive, const char **why) {
    *why = NULL;
    if (J) {
        *why = "a copy is running";
        return false;
    }
    if ((!n)) {
        *why = "nothing selected";
        return false;
    }
    if ((move && (!src->del))) {
        *why = "this drive cannot be changed (read only)";
        return false;
    }
    if ((same_drive && (!strcmp(src_dir, dst_dir)))) {
        *why = "that is the same folder";
        return false;
    }
    if (same_drive)
        for (unsigned k = 0; (k < n);
             (k++)) { // フォルダをそれ自身の中へ写す・移すのは断る
            if ((!(items[k].attr & USBFAT_ATTR_DIR)))
                continue;
            char p[PATH_BYTES];
            join(p, sizeof p, src_dir, items[k].name);
            const size_t l = strlen(p);
            if (((!strncmp(dst_dir, p, l)) &&
                 ((dst_dir[l] == 0) || (dst_dir[l] == '/')))) {
                *why = "a folder cannot go into itself";
                return false;
            }
        }
    J = app_alloc_high(
        sizeof *J, 4,
        "copy job"); // 段取りの間ずっと持つ小さいものは上の端から（2026-11-01: 空きの真ん中に挟まり、NTFS の書き込みの作業場 43KB が取れなかった）
    if ((!J)) {
        *why = "no memory";
        return false;
    }
    memset(J, 0, sizeof *J);
    // 作業領域は同時に持てる数（APPMEM_MAX 32）が限られ、コピーの間はファイラー・行き先のボリューム・fcopy・usbfat の読み出しで 20 を越える。
    // それで PSRAM の並びと置き場を 1 つに、一覧の受け場（SRAM）も 1 つにまとめ、受け場は読み終えたら返す（2026-10-18。足りずに FAT の読み出しの受け場が取れなかった）
    uint8_t *ps = app_alloc_psram_high(((ENT_MAX * sizeof(ent_t)) + POOL_BYTES),
                                       4, "copy job items");
    // 一覧の受け場（SRAM）は、入る大きさまで段階的に落とす（2026-11-09。exFAT・NTFS を開くと SRAM が細かく、
    // 512 件 + 24KB が取れずに「移動が始まらない」になっていた）。読み切れないフォルダは「一部だけ」と出す
    static const struct {
        uint16_t ents;
        uint16_t pool_kb;
    } sizes[] = {
        {LIST_MAX, 24}, {256, 16}, {256, 8}, {128, 4}, {64, 2}, {32, 1},
    };
    uint8_t *ls = NULL;
    unsigned ls_ents = 0, ls_pool = 0;
    for (
        unsigned pass = 0; ((pass < 2u) && (!ls));
        (pass++)) { // 取れなければファイラーの一覧の置き場を返してもらってもう一度（2026-11-13、#78）
        if ((pass && (!app_sram_reclaim())))
            break;
        for (unsigned i = 0; (i < (sizeof sizes / sizeof sizes[0])); (i++)) {
            const unsigned ents = sizes[i].ents,
                           pool = (((unsigned)sizes[i].pool_kb * 1024u));
            ls = app_alloc(((ents * sizeof(usbfat_dirent_t)) + pool), 4,
                           "copy job list");
            if (ls) {
                ls_ents = ents;
                ls_pool = pool;
                break;
            }
        }
    }
    if (((!ps) || (!ls))) {
        if (ps)
            app_free_psram(ps);
        if (ls)
            app_free(ls);
        app_free(J);
        J = NULL;
        *why = "no memory";
        return false;
    }
    J->ents = (ent_t *)(void *)ps;
    J->pool = (((char *)ps + (ENT_MAX * sizeof(ent_t))));
    J->lst.ents = (usbfat_dirent_t *)(void *)ls;
    J->lst.pool = (((char *)ls + (ls_ents * sizeof(usbfat_dirent_t))));
    J->lst.max = ls_ents;
    J->lst.pool_size = ls_pool;
    J->move = move;
    J->same = same_drive;
    J->src = (*src);
    J->dst = (*dst);
    J->top_n = n;
    snprintf(J->src_dir, sizeof J->src_dir, "%s", src_dir);
    snprintf(J->dst_dir, sizeof J->dst_dir, "%s", dst_dir);
    for (unsigned k = 0; (k < n); (k++))
        add_ent(items[k].name, items[k].size, items[k].attr, items[k].mtime,
                items[k].ctime);
    J->st = J_SCAN;
    J->sub = S_IDLE;
    J->i = 0;
    J->dirty = true;
    // 始めてから終わりの窓を閉じるまで FB を隠す（2026-10-24 ユーザー報告: 複数のコピー・移動で画面が乱れた。fcopy は 1 つごとに隠して戻していて、
    // その間の一覧の読み・フォルダの作成・消すのは FB を見せたままだった）
    J->fb_was = vga_fb_visible();
    vga_set_fb_visible(false);
    return true;
}

// 始められなかった操作は、そのフレームでやり直さずに止める（2026-11-08: 深いツリーで「not a valid path」を
// 毎フレーム出し続けて、コピーの窓が「止まった」ままになった）
static void cannot(const char *what, const char *path, const char *why) {
    char t[120];
    snprintf(t, sizeof t, "%s %.44s: %.30s", what, path, (why ? why : "?"));
    finish(false, t);
}

static void free_list(void) {
    if (J->lst.ents) {
        app_free(J->lst.ents);
        J->lst.ents = NULL;
        J->lst.pool = NULL;
    }
} // 一覧の受け場（読み終えたら）
static void free_all(void) {
    if (((J->dvol_ours && J->dvol) && (!fs_busy(J->dvol))))
        fs_close(J->dvol);
    if (J->fb_was)
        vga_set_fb_visible(true);
    app_free_psram(J->ents);
    free_list();
    app_free(J);
    J = NULL;
}

bool fjob_closed(void) {
    if (((!J) || (!J->closed)))
        return false;
    if ((J->dvol && fs_busy(J->dvol)))
        return false;
    free_all();
    return true;
}

static bool io_busy(void) {
    return ((((usbfat_busy() || fsrc_busy()) || fcopy_active()) ||
             (J->dvol && fs_busy(J->dvol))));
}

// 1. 読む: フォルダの一覧を読んで中身を後ろへ足す
static void scan_step(void) {
    if ((J->sub == S_WAIT)) {
        if ((!op_done))
            return;
        J->sub = S_IDLE;
        if ((!op_ok)) {
            char t[96];
            snprintf(t, sizeof t, "could not read %.48s", ent_path(J->i));
            finish(false, t);
            return;
        }
        if (J->lst.truncated)
            J->truncated = true;
        char base[PATH_BYTES];
        snprintf(base, sizeof base, "%s", ent_path(J->i));
        for (unsigned k = 0; (k < J->lst.n); (k++)) {
            const usbfat_dirent_t *e = (&J->lst.ents[k]);
            const char *nm = ((J->lst.pool + e->name_off));
            if (((!strcmp(nm, ".")) || (!strcmp(nm, ".."))))
                continue;
            char rel[PATH_BYTES];
            join(rel, sizeof rel, base, nm);
            const size_t rl = strlen(rel);
            const size_t full =
                ((J->src_dir[0] ? ((strlen(J->src_dir) + 1u) + rl) : rl));
            if (((rl > 255u) || (full > 255u))) {
                J->truncated = true;
                continue;
            } // FAT・exFAT・NTFS のパスの上限
            if ((!add_ent(rel, e->size, e->attr, e->mtime, e->ctime)))
                break;
        }
        J->ents[J->i].listed = 1u;
        J->i++;
        J->dirty = true;
        return;
    }
    while (((J->i < J->n) && (!J->ents[J->i].dir)))
        J->i++;
    if ((J->i >= J->n)) {
        free_list();
        J->st = J_SPACE;
        J->sub = S_IDLE;
        J->dirty = true;
        return;
    }
    if (io_busy())
        return;
    char p[PATH_BYTES];
    join(p, sizeof p, J->src_dir, ent_path(J->i));
    if ((strlen(p) > 255u)) {
        cannot("could not read", p, "the path is too long");
        return;
    }
    J->src.select();
    op_done = false;
    if (J->src.list(p, (&J->lst), op_cb))
        J->sub = S_WAIT;
    else
        cannot("could not read", p,
               "the path is too long or the drive is busy");
}

// 2. 空きを確かめる
static bool dvol_ready(void) {
    if ((J->dst.kind != FCOPY_DST_FS))
        return true;
    if ((!J->dvol)) {
        fsvol_t *v0 = fs_vol(0), *v1 = fs_vol(1);
        if (((v0 && (v0->msc == J->dst.idx)) && (v0->part_lba == J->dst.plba)))
            J->dvol = v0;
        else if (((v1 && (v1->msc == J->dst.idx)) &&
                  (v1->part_lba == J->dst.plba)))
            J->dvol = v1;
        else if (v1) {
            finish(false, "another volume is open (busy)");
            return false;
        } else {
            J->dvol = fs_open(1, J->dst.idx, J->dst.plba, J->dst.fstype);
            if ((!J->dvol)) {
                finish(false, "could not open the destination (no memory?)");
                return false;
            }
            J->dvol_ours = true;
        }
    }
    if ((!fs_ready(
            J->dvol))) { // 開いている途中（fs_error は最後の誤りなので、開いたあとの操作の失敗も返す。開くまでだけ見る）
        if (fs_error(J->dvol))
            finish(false, fs_error(J->dvol));
        return false;
    }
    return (!fs_busy(J->dvol));
}
static void space_step(void) {
    if ((J->sub == S_WAIT)) {
        if ((!op_done))
            return;
        J->sub = S_IDLE;
        if ((!op_ok)) {
            finish(false, (op_why ? op_why : "could not count the free space"));
            return;
        }
        J->free_bytes =
            (((J->dst.kind == FCOPY_DST_FS) ? fs_free_result(J->dvol)
                                            : usbfat_free_result()));
        if ((fjob_free_limit_kb &&
             (J->free_bytes > ((uint64_t)fjob_free_limit_kb * 1024u))))
            J->free_bytes = (((uint64_t)fjob_free_limit_kb * 1024u)); // 試し
        {
            char l[120];
            snprintf(
                l, sizeof l,
                "[filer] copy: %u files, %u folders, %lu KB; free on the destination %lu KB",
                J->files, J->dirs, (unsigned long)(J->total / 1024u),
                (unsigned long)(J->free_bytes / 1024u));
            fio_log(l);
        }
        J->st = (((J->free_bytes < J->total) ? J_ASK : J_RUN));
        J->i = 0;
        J->dirty = true;
        return;
    }
    if ((((!dvol_ready()) || (J->st != J_SPACE)) || io_busy()))
        return;
    if (((J->dst.kind == FCOPY_DST_FS) && (!fs_writable(J->dvol)))) {
        finish(false, "the destination is read only");
        return;
    }
    op_done = false;
    bool started;
    if ((J->dst.kind == FCOPY_DST_FS))
        started = fs_free(J->dvol, op_cb);
    else {
        dst_select();
        started = usbfat_free(op_cb);
    }
    if (started)
        J->sub = S_WAIT;
}

// 3. 写す
static void run_step(void) {
    if (J->retry_wait) { // ドライブが答えなかった: 少し待って同じファイルをやり直す
        if (((int32_t)(to_ms_since_boot(get_absolute_time()) - J->retry_at) <
             0))
            return;
        J->retry_wait = false;
    }
    if ((J->sub ==
         S_WAIT)) { // 待っている操作（フォルダを作る・ファイルを写す・元を消す）
        ent_t *e = (&J->ents[J->i]);
        if (((!e->dir) &&
             (!e->listed))) { // ファイルを写している（listed = 0 写す、1 写した・元を消している）
            bool ok;
            char t[TEXT_COLS + 1];
            if ((!fcopy_result((&ok), t, sizeof t)))
                return;
            if ((!ok)) {
                const bool retryable = ((
                    (((!strstr(t, "no memory")) && (!strstr(t, "too large"))) &&
                     (!strstr(t, "bad name"))) &&
                    (!strstr(t, "read only"))));
                if ((((!J->cancel) && (J->retry < JOB_RETRY_MAX)) &&
                     retryable)) {
                    J->retry++;
                    J->retry_wait = true;
                    J->retry_at =
                        ((to_ms_since_boot(get_absolute_time()) + 2000u));
                    J->sub = S_IDLE;
                    char l[160];
                    snprintf(l, sizeof l,
                             "[filer] copy: retrying %.40s (%u/%u): %.40s",
                             ent_path(J->i), J->retry, JOB_RETRY_MAX, t);
                    fio_log(l);
                    J->dirty = true;
                    return;
                }
                finish(false, (J->cancel ? "stopped" : t));
                return;
            }
            J->retry = 0;
            J->done_bytes += e->size;
            J->files_done++;
            if ((!J->move)) {
                J->sub = S_IDLE;
                J->i++;
                J->dirty = true;
                return;
            }
            e->listed = 1u;
            J->sub = S_IDLE; // 次の段で元を消す
            return;
        }
        if ((!op_done))
            return;
        J->sub = S_IDLE;
        if (((!op_ok) &&
             (!((e->dir && op_why) &&
                strstr(op_why, "exists"))))) { // フォルダがもうあるのは続ける
            char t[96];
            snprintf(t, sizeof t, "%s %.40s: %.30s",
                     (e->dir ? "could not make" : "could not remove"),
                     ent_path(J->i), (op_why ? op_why : "?"));
            finish(false, t);
            return;
        }
        J->i++;
        J->dirty = true;
        return;
    }
    if (J->cancel) {
        finish(false, "stopped");
        return;
    }
    if ((J->i >= J->n)) {
        if (J->move) {
            J->st = J_RMDIR;
            J->i = J->n;
            J->sub = S_IDLE;
        } else
            finish(true, NULL);
        J->dirty = true;
        return;
    }
    if ((((!dvol_ready()) || (J->st != J_RUN)) || io_busy()))
        return;
    const ent_t *e = (&J->ents[J->i]);
    char sp[PATH_BYTES], dp[PATH_BYTES];
    join(sp, sizeof sp, J->src_dir, ent_path(J->i));
    join(dp, sizeof dp, J->dst_dir, ent_path(J->i));
    if (((strlen(sp) > 255u) || (strlen(dp) > 255u))) {
        cannot("could not copy", ent_path(J->i), "the path is too long");
        return;
    }
    snprintf(J->cur, sizeof J->cur, "%s", ent_path(J->i));
    op_done = false;
    if (e->dir) { // フォルダを作る
        bool started;
        if (usbfat_dir_too_deep(dp)) {
            cannot("could not make", dp, "the path is too long");
            return;
        }
        if ((J->dst.kind == FCOPY_DST_FS))
            started = fs_mkdir(J->dvol, dp, op_cb);
        else {
            dst_select();
            started = usbfat_mkdir(dp, op_cb);
        }
        if (started)
            J->sub = S_WAIT;
        else
            cannot("could not make", dp,
                   "the path is too long or the drive is busy");
        return;
    }
    if (e->listed) { // 移動: 写せたので元を消す
        J->src.select();
        if (J->src.del(sp, op_cb))
            J->sub = S_WAIT;
        else
            cannot("could not remove", sp, "the drive is busy");
        return;
    }
    const fcopy_dst_t d = {J->dst.kind,   J->dst.idx, J->dst.plba, J->src.kind,
                           J->dst.fstype, e->attr,    e->mtime,    e->ctime};
    J->src.select();
    const char *why = NULL;
    if ((!fcopy_start(sp, e->size, (&d), dp, (&why)))) {
        char t[96];
        snprintf_clip(t, sizeof t, "could not copy %.40s: %.40s",
                      ent_path(J->i), (why ? why : "?"));
        finish(false, t);
        return;
    }
    J->sub = S_WAIT;
    J->dirty = true;
}

// 4. 元のフォルダを消す（深い順 = 並びの逆）
static void rmdir_step(void) {
    if ((J->sub == S_WAIT)) {
        if ((!op_done))
            return;
        J->sub = S_IDLE;
        if ((!op_ok)) {
            char t[96];
            snprintf_clip(t, sizeof t,
                          "could not remove the folder %.40s: %.30s",
                          ent_path(J->i), (op_why ? op_why : "?"));
            finish(false, t);
            return;
        }
        J->dirty = true;
        return;
    }
    while (((J->i > 0) && (!J->ents[(J->i - 1u)].dir)))
        J->i--;
    if ((J->i == 0)) {
        finish(true, NULL);
        return;
    }
    if (io_busy())
        return;
    J->i--;
    char sp[PATH_BYTES];
    join(sp, sizeof sp, J->src_dir, ent_path(J->i));
    if ((strlen(sp) > 255u)) {
        cannot("could not remove the folder", sp, "the path is too long");
        return;
    }
    snprintf(J->cur, sizeof J->cur, "%s", ent_path(J->i));
    J->src.select();
    op_done = false;
    if (J->src.del(sp, op_cb))
        J->sub = S_WAIT;
    else
        cannot("could not remove the folder", sp, "the drive is busy");
}

void fjob_app_time(void) {
    if ((!J))
        return;
    switch (J->st) {
    case J_SCAN:
        scan_step();
        break;
    case J_SPACE:
        space_step();
        break;
    case J_RUN:
        run_step();
        break;
    case J_RMDIR:
        rmdir_step();
        break;
    default:
        break;
    }
    if ((J && ((J->st == J_RUN) ||
               (J->st == J_RMDIR)))) { // 進みは 10 フレームに 1 回描き直す
        static unsigned tick;
        if ((((++tick) % 10u) == 0))
            J->dirty = true;
    }
}

bool fjob_key(int key) {
    if ((!J))
        return false;
    if ((J->st == J_END)) {
        J->closed = true;
        return true;
    } // どのキーでも閉じる
    if ((J->st == J_ASK)) {
        if (((key == 'y') || (key == 'Y'))) {
            J->st = J_RUN;
            J->i = 0;
            J->dirty = true;
        } else if ((((key == 'n') || (key == 'N')) || (key == KEY_ESC)))
            finish(false, "cancelled (not enough free space)");
        return true;
    }
    if ((key == KEY_ESC)) { // 止める: 写している途中のファイルは打ち切る
        J->cancel = true;
        if (fcopy_active())
            fcopy_cancel();
        if (((J->st == J_SCAN) && (J->sub == S_IDLE)))
            finish(false, "stopped");
        J->dirty = true;
    }
    return true;
}

static void size_text(uint64_t v, char *out, unsigned n) {
    if ((v < (1024u * 1024u)))
        snprintf(out, n, "%lu KB", (unsigned long)((v + 1023u) / 1024u));
    else if ((v < ((1024ull * 1024u) * 1024u)))
        snprintf(out, n, "%lu.%lu MB", (unsigned long)(v >> 20),
                 (unsigned long)(((v & 0xFFFFFu) * 10u) >> 20));
    else
        snprintf(out, n, "%lu.%02lu GB", (unsigned long)(v >> 30),
                 (unsigned long)(((v & 0x3FFFFFFFu) * 100u) >> 30));
}

void fjob_draw(void) {
    if ((!J))
        return;
    for (unsigned r = 0; (r < BOX_H); (r++))
        for (unsigned k = 0; (k < BOX_W); (k++))
            text_put((BOX_X + k), (BOX_Y + r), ' ', C_BOX);
    char l[TEXT_COLS * 3], a[24], b[24];
    const char *what = ((J->move ? L("移動") : L("コピー")));
    switch (J->st) {
    case J_SCAN:
        snprintf(l, sizeof l, L(" %s: フォルダを読んでいます... %u 個"), what,
                 J->n);
        break;
    case J_SPACE:
        snprintf(l, sizeof l, L(" %s: 行き先の空きを数えています..."), what);
        break;
    case J_ASK:
        snprintf(l, sizeof l, L(" %s: 行き先の空きが足りません"), what);
        break;
    case J_RMDIR:
        snprintf(l, sizeof l, L(" 移動: 元のフォルダを消しています"));
        break;
    case J_END:
        snprintf(l, sizeof l, " %s: %s", what,
                 (J->ok ? L("終了しました") : L("止まりました")));
        break;
    default:
        snprintf(l, sizeof l, L(" %s中%s"), what,
                 (J->cancel ? L("（止めています）") : ""));
        break;
    }
    text_puts_clip((BOX_X + 1u), BOX_Y, l, (BOX_W - 2u), C_BOX);
    // コピー元・コピー先のフォルダ（2026-11-11、ユーザー指示）。ドライブ文字も付ける。長いパスは BOX_W で切る
    char sp[PATH_BYTES + 8], dp[PATH_BYTES + 8];
    if (((J->top_n == 1u) && J->n)) {
        // 1 項目だけ選んだ: 元のフォルダ + その項目（フォルダならそのフォルダ名まで）
        snprintf(sp, sizeof sp, "%c:/%s%s%s",
                 (J->src.letter ? J->src.letter : '?'), J->src_dir,
                 (J->src_dir[0] ? "/" : ""), ent_path(0));
    } else {
        snprintf(sp, sizeof sp, "%c:/%s", (J->src.letter ? J->src.letter : '?'),
                 J->src_dir);
    }
    snprintf(dp, sizeof dp, "%c:/%s", (J->dst.letter ? J->dst.letter : '?'),
             J->dst_dir);
    snprintf(l, sizeof l, L(" 元: %s"), sp);
    text_puts_clip((BOX_X + 1u), (BOX_Y + 1u), l, (BOX_W - 2u), C_BOX);
    snprintf(l, sizeof l, L(" 先: %s"), dp);
    text_puts_clip((BOX_X + 1u), (BOX_Y + 2u), l, (BOX_W - 2u), C_BOX);
    // プログレスバー（合計の大きさに対する進み。写している途中のファイルの分も）
    uint64_t done = J->done_bytes;
    if (((J->st == J_RUN) && fcopy_active())) {
        uint32_t d, s;
        fcopy_progress((&d), (&s));
        done += d;
    }
    if (((J->st == J_END) && J->ok))
        done = J->total;
    const unsigned fill = ((J->total ? (unsigned)((done * BAR_W) / J->total)
                                     : ((J->st == J_END) ? BAR_W : 0u)));
    const unsigned bx = ((BOX_X + ((BOX_W - BAR_W) / 2u)));
    for (unsigned k = 0; (k < BAR_W); (k++))
        text_put((bx + k), (BOX_Y + 4u), ' ',
                 ((k < fill) ? C_BAR_ON : C_BAR_OFF));
    if ((J->st == J_END)) { // 終わったら、バーの上に「終了しました」
        const char *t = ((J->ok ? L("終了しました") : L("止まりました")));
        unsigned tw = 0;
        for (const char *q = t; (*q); (q++))
            if ((((uint8_t)(*q) & 0xC0u) != 0x80u))
                tw += ((((uint8_t)(*q) < 0x80u) ? 1u : 2u)); // 桁（全角は 2）
        text_puts((bx + ((BAR_W > tw) ? ((BAR_W - tw) / 2u) : 0u)),
                  (BOX_Y + 4u), t, (J->ok ? C_BAR_ON : TATTR(15, 2)));
    }
    size_text(done, a, sizeof a);
    size_text(J->total, b, sizeof b);
    snprintf(l, sizeof l,
             L(" ファイル %u / %u 個  フォルダ %u 個  %s / %s  (%u%%)%s"),
             J->files_done, J->files, J->dirs, a, b,
             (J->total ? (unsigned)((done * 100u) / J->total) : 100u),
             (J->truncated ? L("  多すぎるので一部だけ") : ""));
    text_puts_clip((BOX_X + 1u), (BOX_Y + 6u), l, (BOX_W - 2u), C_BOX);
    if ((J->st == J_ASK)) {
        size_text(J->total, a, sizeof a);
        size_text(J->free_bytes, b, sizeof b);
        snprintf(l, sizeof l, L(" 要る大きさ %s、空き %s。続けますか？"), a, b);
        text_puts_clip((BOX_X + 1u), (BOX_Y + 6u), l, (BOX_W - 2u), C_WARN);
        text_puts_clip((BOX_X + 1u), (BOX_Y + 8u), L(" Y: 続ける   N / ESC: やめる"), (BOX_W - 2u), C_BOX);
        filer_frame(BOX_X, BOX_Y, BOX_W, BOX_H);
        return;
    }
    if ((J->st == J_END)) {
        if (((!J->ok) && J->result[0])) {
            char ja[FJA_MAX];
            fstr_msg(J->result, ja, sizeof ja);
            snprintf_clip(l, sizeof l, " %s", ja);
            text_puts_clip((BOX_X + 1u), (BOX_Y + 6u), l, (BOX_W - 2u), C_WARN);
        }
        text_puts_clip((BOX_X + 1u), (BOX_Y + 8u), L(" 何かキーを押すと閉じます"), (BOX_W - 2u), C_BOX);
        filer_frame(BOX_X, BOX_Y, BOX_W, BOX_H);
        return;
    }
    if (J->cur[0]) {
        snprintf(l, sizeof l, " %s", J->cur);
        text_puts_clip((BOX_X + 1u), (BOX_Y + 7u), l, (BOX_W - 2u), C_BOX);
    }
    text_puts_clip((BOX_X + 1u), (BOX_Y + 9u), L(" ESC: 止める"), (BOX_W - 2u), C_BOX);
    filer_frame(BOX_X, BOX_Y, BOX_W, BOX_H);
}
