// ISO9660 のファイラーのための口。説明は isofs.h。
//
// 【構造】LBA 16 からボリューム記述子（1つ 2048 バイト、[0] 型 1 基本 / 2 補助 / 255 終端、[1..5] "CD001"）。
//   記述子の [156..189] がルートディレクトリのレコード。補助記述子の [88..90] が 25 2F 40|43|45 なら Joliet。
// 【ディレクトリレコード】[0] 長さ / [2..5] 位置 LBA（両エンディアンの前半 = LSB 側）/ [10..13] 大きさ / [25] 属性
//   （bit1 フォルダ、bit7 続きの区画がある）/ [32] 名前の長さ / [33..] 名前（0x00 = "."、0x01 = ".."）。
//   レコードはセクタをまたがない（セクタの残りは 0 で埋まる）。
// 【流れ】ボリューム記述子を読む -> パスの段ごとにディレクトリを読んで名前を探して降りる -> 一覧なら全部詰める、
//   読み出しならファイルの区画を 8 セクタ（16KB）ずつ読んで受け手へ。
#include "input/isofs.h"
#include "fs/fstime.h"
#include "input/usbufi.h"
#include "mem/appmem.h"
#if defined(PICO_ON_DEVICE) || defined(__arm__)
#include "hardware/sync.h"
static inline uint32_t isofs_irq_save(void) {
    return save_and_disable_interrupts();
}
static inline void isofs_irq_restore(uint32_t s) {
    restore_interrupts(s);
}
#else
// ホスト試験（scripts/host_iso）は Pico SDK を入れずにこのファイルをそのままコンパイルする
static inline uint32_t isofs_irq_save(void) {
    return 0u;
}
static inline void isofs_irq_restore(uint32_t s) {
    (void)s;
}
#endif

#include <stdio.h>
#include <string.h>

#define SEC 2048u
#define RUN 8u // 1回に読むセクタ数（16KB。ビュアーのリングの空きに合わせる）
#define PATH_MAX_B 255u
#define VD_MAX 16u // ボリューム記述子を探す数の上限

enum { OP_LIST, OP_STREAM };
static struct {
    bool busy, quiet;
    uint8_t op;
    uint8_t *
        buf; // RUN セクタ（app_alloc。SRAM が無ければ app_alloc_psram、2026-11-28）
    bool buf_psram;
    char path[PATH_MAX_B + 1];
    unsigned comp_off[16], comp_len[16], levels, level;
    bool joliet;
    uint32_t root_lba, root_len;
    uint32_t vd; // 読んでいるボリューム記述子の番号
    // ディレクトリを読む進み
    uint32_t d_lba, d_left; // 次に読む LBA、残りのバイト数
    uint32_t n_secs;        // いま読んでいるセクタ数
    // ストリーム
    uint32_t f_lba, f_left;
    volatile bool pause_req, paused, cancel_req;
    volatile bool
        resume_req; // 止まる前に「再開」が来た（2026-10-29。環がいっぱいの境目で止まったままになるのを防ぐ）
    usbfat_stream_t s;
    usbfat_list_t *out;
    usbfat_write_done_fn done;
} I;

static uint32_t rd32le(const uint8_t *p) {
    return (
        ((((uint32_t)p[0] | ((uint32_t)p[1] << 8)) | ((uint32_t)p[2] << 16)) |
         ((uint32_t)p[3] << 24)));
}

// 仮想 CD-ROM イメージ（src/storage/vimg.c、2026-12-06）。ホスト試験では weak
// スタブで素通し
typedef void (*isofs_vimg_done_fn)(bool ok);
__attribute__((weak)) bool vimg_cd_io(unsigned slot, uint32_t lba, uint32_t n,
                                      uint8_t *dst, isofs_vimg_done_fn done) {
    (void)slot;
    (void)lba;
    (void)n;
    (void)dst;
    (void)done;
    return false;
}
static int vimg_slot = -1;
void isofs_use_vimg(int slot) {
    if ((!I.busy)) {
        vimg_slot = slot;
    }
}

bool isofs_busy(void) {
    return I.busy;
}

static void buf_free(void) {
    if (I.buf_psram)
        app_free_psram(I.buf);
    else
        app_free(I.buf);
    I.buf = NULL;
    I.buf_psram = false;
}

static void finish(void) {
    if (I.buf) {
        buf_free();
    }
    I.busy = false;
}

static void fail(const char *why) {
    printf("[iso] %s: FAILED -- %s\n", (I.path[0] ? I.path : "/"), why);
    const uint8_t op = I.op;
    usbfat_write_done_fn done = I.done;
    void (*end)(bool) = I.s.end;
    finish();
    if ((op == OP_LIST)) {
        if (done)
            done(false, why);
    } else if (end)
        end(false);
}

// ---- 名前 ----
// UTF-16BE の名前（Joliet）-> UTF-8
static unsigned joliet_name(const uint8_t *n, unsigned nlen, char *out,
                            unsigned max) {
    unsigned k = 0;
    for (unsigned i = 0; ((i + 1u) < nlen); (i += 2u)) {
        uint32_t c = ((((uint32_t)n[i] << 8) | n[(i + 1u)]));
        if ((((c >= 0xD800u) && (c < 0xDC00u)) && ((i + 3u) < nlen))) {
            const uint32_t lo = ((((uint32_t)n[(i + 2u)] << 8) | n[(i + 3u)]));
            if (((lo >= 0xDC00u) && (lo < 0xE000u))) {
                c = (((0x10000u + ((c - 0xD800u) << 10)) + (lo - 0xDC00u)));
                i += 2u;
            }
        }
        if ((c == ';'))
            break; // 版数（Joliet でも付くことがある）
        const unsigned len =
            (((c < 0x80u) ? 1u
                          : ((c < 0x800u) ? 2u : ((c < 0x10000u) ? 3u : 4u))));
        if (((k + len) >= max))
            break;
        if ((len == 1u)) {
            out[(k++)] = (char)c;
            continue;
        }
        out[(k++)] =
            (char)(((len == 2u) ? 0xC0u : ((len == 3u) ? 0xE0u : 0xF0u)) |
                   (c >> (6u * (len - 1u))));
        for (unsigned j = (len - 1u); (j > 0); (j--))
            out[(k++)] = (char)(0x80u | ((c >> (6u * (j - 1u))) & 0x3Fu));
    }
    out[k] = 0;
    return k;
}

// レコードの名前を UTF-8 に（Joliet は UTF-16BE、基本は ";1" と末尾の "." を外す）。戻り値はバイト数
static unsigned rec_name(const uint8_t *e, char *out, unsigned max) {
    const unsigned nlen = e[32];
    const uint8_t *n = ((e + 33));
    if (I.joliet)
        return joliet_name(n, nlen, out, max);
    unsigned k = 0;
    for (unsigned i = 0; (((i < nlen) && ((k + 1u) < max)) && (n[i] != ';'));
         (i++))
        out[(k++)] = ((((n[i] >= 0x20) && (n[i] < 0x7F)) ? (char)n[i] : '?'));
    if ((k && (out[(k - 1u)] == '.')))
        k--; // 拡張子の無い名前の "NAME." -> "NAME"
    out[k] = 0;
    return k;
}

static int fold(int c) {
    return ((((c >= 'a') && (c <= 'z')) ? (c - 32) : c));
}
static bool name_eq(const char *a, unsigned alen,
                    const char *b) { // 英字の大文字小文字を区別しない
    unsigned i = 0;
    for (; ((i < alen) && b[i]); (i++))
        if ((fold((uint8_t)a[i]) != fold((uint8_t)b[i])))
            return false;
    return (((i == alen) && (!b[i])));
}

// ---- 読む ----
static void step(void);
static void io_done(bool ok);
static bool read_run(uint32_t lba, uint32_t n) {
    I.n_secs = n;
    const bool ok =
        ((vimg_slot >= 0) ? vimg_cd_io((unsigned)vimg_slot, lba, n, I.buf,
                                       io_done)
                          : usbufi_cd_io(lba, n, I.buf, io_done));
    if ((!ok)) {
        fail("the drive is busy");
        return false;
    }
    return true;
}

enum { PH_VD, PH_DIR, PH_FILE };
static uint8_t phase;

static void dir_begin(uint32_t lba, uint32_t len) {
    I.d_lba = lba;
    I.d_left = len;
    phase = PH_DIR;
    step();
}

// 記録の日時（18 バイト目から 7 バイト: 年 - 1900・月・日・時・分・秒・グリニッジからの差（15 分単位、符号つき））-> UTC の秒
static uint32_t
rec_time(const uint8_t *e) { // 暦の計算は fs_civil_utc（SRAM に 1 つ）
    const uint8_t *t = ((e + 18));
    return fs_civil_utc((1900 + t[0]), t[1], t[2], t[3], t[4], t[5],
                        ((int8_t)t[6] * 15));
}

// 一覧に1項目詰める。CD は書けないので、どれも読み出し専用の印。隠しの印（ファイルの印の bit0）も載せる
static void list_add(const char *nm, unsigned nl, bool dir, uint32_t size,
                     const uint8_t *e) {
    usbfat_list_t *L = I.out;
    if (((L->n >= L->max) || (((L->pool_used + nl) + 1u) > L->pool_size))) {
        L->truncated = true;
        return;
    }
    usbfat_dirent_t *d = (&L->ents[(L->n++)]);
    memcpy((L->pool + L->pool_used), nm, (nl + 1u));
    d->size = ((dir ? 0u : size));
    d->name_off = (uint16_t)L->pool_used;
    d->name_len = (uint8_t)((nl > 255u) ? 255u : nl);
    d->attr = (uint8_t)(((dir ? USBFAT_ATTR_DIR : USBFAT_ATTR_ARCHIVE) |
                         USBFAT_ATTR_RO) |
                        ((e[25] & 1u) ? USBFAT_ATTR_HIDDEN : 0u));
    d->mtime = ((d->ctime = ((d->atime = rec_time(e)))));
    L->pool_used += ((nl + 1u));
}

// 名前が一致した項目: 途中の段（一覧なら最後の段も）はフォルダへ降りる、読み出しの最後の段はファイルを読み始める
static void found(const uint8_t *e, bool dir) {
    const uint32_t lba = rd32le((e + 2)), size = rd32le((e + 10));
    if ((((I.level + 1u) < I.levels) || (I.op == OP_LIST))) {
        if ((!dir)) {
            fail("a name on the way is not a directory");
            return;
        }
        I.level++;
        dir_begin(lba, size);
        return;
    }
    if (dir) {
        fail("that is a directory");
        return;
    }
    if ((e[25] & 0x80u)) {
        fail("multi-extent files are not supported");
        return;
    }
    I.f_lba = lba;
    I.f_left = size;
    phase = PH_FILE;
    if (I.s.start)
        I.s.start(size);
    if ((!size)) {
        void (*end)(bool) = I.s.end;
        finish();
        if (end)
            end(true);
        return;
    }
    step();
}

// ディレクトリの1回分（n_secs セクタ）を見る。true なら次の段へ移った（またはファイルの読み出しを始めた・失敗した）
static bool dir_chunk(void) {
    const bool listing = (((I.op == OP_LIST) && (I.level == I.levels)));
    for (uint32_t s = 0; (s < I.n_secs); (s++)) {
        const uint8_t *b = ((I.buf + (s * SEC)));
        for (unsigned o = 0; ((o + 33u) <= SEC);) {
            const uint8_t *e = ((b + o));
            const unsigned rec = e[0];
            if (((!rec) || ((o + rec) > SEC)))
                break; // このセクタはここまで
            o += rec;
            if (((e[32] == 1) && ((e[33] == 0) || (e[33] == 1))))
                continue; // "." ".."（隠し属性 bit0 も表示・操作対象にする）
            const bool dir = (((e[25] & 0x02u) != 0));
            char nm[256];
            const unsigned nl = rec_name(e, nm, sizeof nm);
            if (listing) {
                list_add(nm, nl, dir, rd32le((e + 10)), e);
                continue;
            }
            if ((!name_eq((I.path + I.comp_off[I.level]), I.comp_len[I.level],
                          nm)))
                continue;
            found(e, dir);
            return true;
        }
    }
    return false;
}

static void vd_done(void) { // ボリューム記述子を1つ
    const uint8_t *b = I.buf;
    if (memcmp((b + 1), "CD001", 5)) {
        fail("not an ISO9660 disc");
        return;
    }
    if (((b[0] == 255) || ((++I.vd) >= VD_MAX))) { // 終端: ルートから降りる
        if ((!I.root_lba)) {
            fail("no root directory");
            return;
        }
        I.level = 0;
        dir_begin(I.root_lba, I.root_len);
        return;
    }
    const bool joliet =
        (((((b[0] == 2) && (b[88] == 0x25)) && (b[89] == 0x2F)) &&
          (((b[90] == 0x40) || (b[90] == 0x43)) || (b[90] == 0x45))));
    if ((((b[0] == 1) && (!I.root_lba)) ||
         joliet)) { // Joliet があればそちらを使う
        I.root_lba = rd32le(((b + 156) + 2));
        I.root_len = rd32le(((b + 156) + 10));
        I.joliet = joliet;
    }
    read_run((16u + I.vd), 1);
}

static void dir_done(void) { // ディレクトリの1回分
    const uint32_t got = ((I.n_secs * SEC));
    if (dir_chunk())
        return;
    I.d_lba += I.n_secs;
    I.d_left = (((I.d_left > got) ? (I.d_left - got) : 0u));
    if (I.d_left) {
        step();
        return;
    }
    if (((I.op == OP_LIST) && (I.level == I.levels))) { // 一覧を終えた
        if ((!I.quiet))
            printf("[iso] %s/: %u entries%s\n", I.path, I.out->n,
                   (I.joliet ? " (Joliet)" : ""));
        usbfat_write_done_fn done = I.done;
        finish();
        if (done)
            done(true, NULL);
        return;
    }
    fail(((((I.level + 1u) < I.levels) || (I.op == OP_LIST))
              ? "a directory on the way does not exist"
              : "no such file"));
}

static void file_done(void) { // ファイルの1回分: 受け手へ
    const uint32_t got = ((I.n_secs * SEC)),
                   n = (((got < I.f_left) ? got : I.f_left));
    I.f_left -= n;
    I.f_lba += I.n_secs;
    const int r = ((I.cancel_req ? 0 : I.s.data(I.buf, n)));
    if (((!r) || (!I.f_left))) {
        void (*end)(bool) = I.s.end;
        finish();
        if (end)
            end(((r != 0) || (!I.f_left)));
        return;
    }
    if ((r ==
         2)) { // 環がいっぱい: 止める（ただし再開の頼みが先に来ていたら止めない）
        const uint32_t s = isofs_irq_save();
        if (I.resume_req)
            I.resume_req = false;
        else
            I.pause_req = true;
        isofs_irq_restore(s);
    }
    step();
}

static void io_done(bool ok) {
    if ((!I.busy))
        return;
    if ((!ok)) {
        fail("read error");
        return;
    }
    if ((phase == PH_VD))
        vd_done();
    else if ((phase == PH_DIR))
        dir_done();
    else
        file_done();
}

static void step(void) {
    bool canceled = false;
    uint32_t s = isofs_irq_save();
    if (I.cancel_req) {
        I.cancel_req = false;
        canceled = true;
    }
    isofs_irq_restore(s);
    if (canceled) {
        void (*end)(bool) = I.s.end;
        finish();
        if (end)
            end(false);
        return;
    }
    bool do_pause = false;
    s = isofs_irq_save();
    if (I.pause_req) {
        I.pause_req = false;
        do_pause = true;
    }
    isofs_irq_restore(s);
    if (do_pause) {
        s = isofs_irq_save();
        if (I.cancel_req) {
            I.cancel_req = false;
            canceled = true;
            do_pause = false;
            // 止まる直前に取り消された
        } else if (I.resume_req) {
            I.resume_req = false;
            do_pause = false;
            // 止まる直前に再開の頼みが来た
        } else
            I.paused = true;
        isofs_irq_restore(s);
        if (canceled) {
            void (*end)(bool) = I.s.end;
            finish();
            if (end)
                end(false);
            return;
        }
        if (do_pause)
            return;
    }
    if ((phase == PH_DIR)) {
        const uint32_t secs = ((((I.d_left + SEC) - 1u) / SEC));
        read_run(I.d_lba, ((secs < RUN) ? secs : RUN));
    } else {
        const uint32_t secs = ((((I.f_left + SEC) - 1u) / SEC));
        read_run(I.f_lba, ((secs < RUN) ? secs : RUN));
    }
}

// ---- 始める ----
// 【2026-11-19】名前を begin から isofs_begin に。crash.c の __not_in_flash_func(begin) と同名で、
// GCC 14 はこちらを begin.part.0 に分けず begin のまま残すため、check_sram_funcs.py が名前で
// 取り違えて app_alloc / app_free を「熱い経路の確保」と見る（GCC 10 は .part.0 で素通りしていた）。
// png.c の feed -> inflate_feed と同じ理由（docs/notes/devenv.md の 2026-11-07）。
static bool isofs_begin(uint8_t op, const char *path) {
    if (I.busy) {
        printf("[iso] busy\n");
        return false;
    }
    if ((!usbufi_cd_ready())) {
        printf("[iso] the optical drive is not ready\n");
        return false;
    }
    while ((((*path) == '/') || ((*path) == '\\')))
        path++;
    const size_t len = strlen(path);
    if ((len > PATH_MAX_B))
        return false;
    // SRAM が無ければ PSRAM（2026-11-28、ユーザー指示「ストレージは PSRAM も使って遅くても動く」）。光学の側が PSRAM の置き場を
    // SRAM の受け場（ufi bounce）で区切って写すので、USB が PSRAM へ直に書くことはない
    I.buf = app_alloc((RUN * SEC), 4, "iso read");
    I.buf_psram = false;
    if ((!I.buf)) {
        I.buf = app_alloc_psram((RUN * SEC), 4, "iso read");
        I.buf_psram = ((I.buf != NULL));
    }
    if ((!I.buf)) {
        printf("[iso] no room for the buffer\n");
        return false;
    }
    memcpy(I.path, path, (len + 1u));
    I.levels = 0;
    unsigned st = 0;
    for (unsigned i = 0; (i <= len); (i++)) {
        if ((((I.path[i] != '/') && (I.path[i] != '\\')) && I.path[i]))
            continue;
        if ((i > st)) {
            if ((I.levels >= 16u)) {
                buf_free();
                return false;
            }
            I.comp_off[I.levels] = st;
            I.comp_len[I.levels] = ((i - st));
            I.levels++;
        }
        st = ((i + 1u));
    }
    if (((op == OP_STREAM) && (!I.levels))) {
        buf_free();
        return false;
    }
    I.op = op;
    I.busy = true;
    I.quiet = usbfat_quiet;
    I.root_lba = ((I.root_len = 0));
    I.joliet = false;
    I.vd = 0;
    I.pause_req = ((I.paused = ((I.cancel_req = ((I.resume_req = false))))));
    phase = PH_VD;
    return read_run(16, 1);
}

bool isofs_list(const char *path, usbfat_list_t *out,
                usbfat_write_done_fn done) {
    if (I.busy) {
        printf("[iso] busy\n");
        return false;
    } // 走っている操作の受け口（I.out・I.done）を書き換える前に（2026-11-07）
    out->n = 0;
    out->pool_used = 0;
    out->truncated = false;
    I.out = out;
    I.done = done;
    memset((&I.s), 0, sizeof I.s);
    return isofs_begin(OP_LIST, path);
}

bool isofs_stream(const char *path, const usbfat_stream_t *s) {
    if (I.busy) {
        printf("[iso] busy\n");
        return false;
    } // 同上（2026-11-07）
    I.s = (*s);
    I.done = NULL;
    I.out = NULL;
    return isofs_begin(OP_STREAM, path);
}

void isofs_stream_resume(void) {
    if ((!I.busy))
        return;
    bool run = false;
    const uint32_t s = isofs_irq_save();
    if (I.paused) {
        I.paused = false;
        run = true;
    } else if (I.pause_req) {
        I.pause_req = false;
        // まだ止まっていない: 予約を取り消すだけ
    } else
        I.resume_req =
            true; // 止まる前に来た: 次の pause を飛ばす（2026-10-29）
    isofs_irq_restore(s);
    if (run)
        step();
}

void isofs_stream_cancel(void) {
    if ((!I.busy))
        return;
    bool run = false;
    const uint32_t s = isofs_irq_save();
    I.cancel_req = true;
    if (I.paused) {
        I.paused = false;
        run = true;
    } else if (I.pause_req) {
        I.pause_req = false;
        I.resume_req = true;
    } // 止まる予定を飛ばして、次の step で取り消す
    isofs_irq_restore(s);
    if (run)
        step();
}

void isofs_device_gone(void) {
    if ((!I.busy))
        return;
    printf("[iso] the drive went away\n");
    fail("the drive went away");
}
