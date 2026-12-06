// ドライブ文字の固定（2026-11-16、fdrvfix.h）。表は PSRAM（FDRVFIX_ROWS 行、初めて使うときに取る）。
// 読み書きは fio の裏の仕事（fmenu.c と同じ作法: S: の間は FB を隠す、終わったら rbfs_finish）。
// ファイルの形（1 行 1 つ、# は注釈）:  1 K msc 0BC2:2322 1 976773168 NA8ABCDE
//   有効(1)/無効(0)・文字・種類（msc / fdd / cd）・VID:PID・区画の番号（- = 区画なし）・容量（ブロック数）・シリアル（無ければ省く）
// sscanf・strtoul は newlib の大きな一式（約 8KB）を SRAM に引き込むので使わない
#include "filer/fdrvfix.h"
#include "mem/vmem.h"
#include "ruby/rbfs.h"
#include "video/vga.h"

#include <stdio.h>
#include <string.h>

#define CFG_PATH "S:/SystemSettings/DriveLetters.cfg"
#define CFG_MAX 8192u

static fdrvfix_t *FX; // FDRVFIX_ROWS 行（PSRAM）
static bool want_load, want_save;
static bool
    busy; // 読み書きの最中（rbfs の待ちの間もファイラーの画面は回り、書き足しが来る。2026-11-16）

enum {
    K_MSC = 0,
    K_FDD = 1,
    K_CD = 2
}; // filer.c の DRV_MSC / DRV_FDD / DRV_CD と同じ並び
static const char *kind_name(uint8_t k) {
    return (((k == K_FDD) ? "fdd" : ((k == K_CD) ? "cd" : "msc")));
}

// 有効な行の索引（2026-11-16）: ファイラーは毎フレームドライブの一覧を作り直し、そのたびに照合と予約の確かめを呼ぶ。
// 表（64 行）はキャッシュを通らない PSRAM なので、毎回全部の行を引くとアプリ時間を食い、修飾キーとカーソルの描き直しが
// 最大 1 秒遅れた（109 キーボードで「もっさり」）。有効な行（8 つまで）の番号と、固定した文字のビットだけを SRAM に持ち、表を
// 書き替えたときに作り直す
static uint8_t on_rows[FDRVFIX_ON_MAX];
static unsigned on_cnt;
static uint32_t on_mask;
static void reindex(void);
static bool table(void) {
    if (((!FX) && (FX = pmem_alloc((sizeof(fdrvfix_t) * FDRVFIX_ROWS), 4,
                                   VMEM_HEAP_HIGH, "drive letters"))))
        memset(FX, 0, (sizeof(fdrvfix_t) * FDRVFIX_ROWS));
    return ((FX != NULL));
}
void fdrvfix_start(void) {
    want_load = true;
}
bool fdrvfix_want(void) {
    return ((want_load || want_save));
}
const fdrvfix_t *fdrvfix_at(unsigned i) {
    return (((FX && (i < FDRVFIX_ROWS)) ? (&FX[i]) : NULL));
}

static char up(char c) {
    return ((((c >= 'a') && (c <= 'z')) ? (char)(c - 32) : c));
}
static bool hex16(const char **p, uint16_t *out) {
    unsigned v = 0, n = 0;
    for (; (n < 4u); (n++), ((*p)++)) {
        const char c = (*(*p));
        const int d =
            ((((c >= '0') && (c <= '9'))
                  ? (c - '0')
                  : (((c >= 'a') && (c <= 'f'))
                         ? ((c - 'a') + 10)
                         : (((c >= 'A') && (c <= 'F')) ? ((c - 'A') + 10)
                                                       : -1))));
        if ((d < 0))
            break;
        v = (((v * 16u) + (unsigned)d));
    }
    *out = (uint16_t)v;
    return ((n > 0));
}
static uint32_t dec32(const char *p) {
    uint32_t v = 0;
    while ((((*p) >= '0') && ((*p) <= '9')))
        v = (((v * 10u) + (uint32_t)((*(p++)) - '0')));
    return v;
}
static unsigned n_on(void) {
    unsigned n = 0;
    for (unsigned i = 0; (FX && (i < FDRVFIX_ROWS)); (i++))
        if ((FX[i].letter && FX[i].on))
            n++;
    return n;
}

static void parse(char *s) {
    char *tok[8];
    int n = 0;
    for (char *p = s; ((*p) && (n < 8));) {
        while (((((*p) == ' ') || ((*p) == '\t')) || ((*p) == '\r')))
            p++;
        if (((!(*p)) || ((*p) == '#')))
            break;
        tok[(n++)] = p;
        while (((((*p) && ((*p) != ' ')) && ((*p) != '\t')) && ((*p) != '\r')))
            p++;
        if ((*p))
            *p++ = 0;
    }
    if ((n < 6))
        return;
    const char L = up(tok[1][0]);
    if ((((tok[1][1] || (L < 'A')) || (L > 'Z')) || (L == 'S')))
        return;
    uint16_t vid = 0, pid = 0;
    const char *q = tok[3];
    if ((((!hex16((&q), (&vid))) || ((*(q++)) != ':')) ||
         (!hex16((&q), (&pid)))))
        return;
    fdrvfix_t f;
    memset((&f), 0, sizeof f);
    f.on = ((tok[0][0] == '1'));
    f.letter = L;
    f.kind =
        (((!strcmp(tok[2], "fdd")) ? K_FDD
                                   : ((!strcmp(tok[2], "cd")) ? K_CD : K_MSC)));
    f.vid = vid;
    f.pid = pid;
    f.part = (((tok[4][0] == '-') ? FDRVFIX_PART_ANY : (uint8_t)dec32(tok[4])));
    f.blocks = dec32(tok[5]);
    if ((n >= 7))
        snprintf(f.serial, sizeof f.serial, "%s", tok[6]);
    if ((f.on &&
         ((n_on() >= FDRVFIX_ON_MAX) ||
          fdrvfix_reserved(L)))) { // 9 つ目・文字のぶつかりは無効として読む
        printf("[drvfix] %c: %04X:%04X: read as disabled (%s)\n", L, vid, pid,
               ((n_on() >= FDRVFIX_ON_MAX)
                    ? "8 are enabled already"
                    : "the letter is used by another enabled row"));
        f.on = false;
    }
    if ((fdrvfix_find(f.kind, f.vid, f.pid, f.serial, f.blocks, f.part) >= 0))
        return; // 同じ行が 2 つ
    for (unsigned i = 0; (i < FDRVFIX_ROWS); (i++))
        if ((!FX[i].letter)) {
            FX[i] = f;
            reindex();
            return;
        }
}

static void load(void) {
    if ((!table()))
        return;
    memset(FX, 0, (sizeof(fdrvfix_t) * FDRVFIX_ROWS));
    reindex();
    bool dir = false;
    uint32_t size = 0;
    if ((((rbfs_stat(CFG_PATH, (&dir), (&size)) || dir) || (!size)) ||
         (size >= CFG_MAX)))
        return;
    char *buf = pmem_alloc(CFG_MAX, 4, VMEM_HEAP_HIGH,
                           "drive letters read"); // SRAM を使わない
    if ((!buf))
        return;
    uint32_t got = 0;
    if ((!rbfs_read(CFG_PATH, (uint8_t *)buf, size, (&got)))) {
        buf[got] = 0;
        for (char *s = buf; (*s);) {
            char *e = strchr(s, '\n');
            if (e)
                *e = 0;
            parse(s);
            if ((!e))
                break;
            s = ((e + 1));
        }
    }
    pmem_free(buf);
}

static void save(void) {
    if ((!FX))
        return;
    char *buf = pmem_alloc(CFG_MAX, 4, VMEM_HEAP_HIGH, "drive letters write");
    if ((!buf))
        return;
    unsigned k = (unsigned)snprintf(
        buf, CFG_MAX,
        "# ドライブ文字の固定。見かけた機器を区画ごとに無効（0）で書き足す。頭を 1 にした行（8 つまで）だけが文字を固定する\n"
        "# ファイラーのドライブの窓の F2（有効・無効）/ F3（文字を決めて有効）。手で書き替えたら Ctrl+R で読み直す\n"
        "# 有効(1/0) 文字 種類(msc/fdd/cd) VID:PID 区画の番号(- = 区画なし) 容量(ブロック数) シリアル(無ければ省く)\n");
    unsigned n = 0;
    for (unsigned i = 0; ((i < FDRVFIX_ROWS) && (k < CFG_MAX)); (i++)) {
        const fdrvfix_t *f = (&FX[i]);
        if ((!f->letter))
            continue;
        char part[8];
        if ((f->part == FDRVFIX_PART_ANY))
            snprintf(part, sizeof part, "-");
        else
            snprintf(part, sizeof part, "%u", f->part);
        k += (unsigned)snprintf(
            (buf + k), (CFG_MAX - k), "%c %c %s %04X:%04X %s %lu%s%s\n",
            (f->on ? '1' : '0'), f->letter, kind_name(f->kind), f->vid, f->pid,
            part, (unsigned long)f->blocks, (f->serial[0] ? " " : ""),
            f->serial);
        n++;
    }
    const rbfs_err_t e = rbfs_write(CFG_PATH, (const uint8_t *)buf,
                                    ((k < CFG_MAX) ? k : (CFG_MAX - 1u)));
    pmem_free(buf);
    printf("[drvfix] wrote %u rows (%u enabled) to %s (%s)\n", n, n_on(),
           CFG_PATH, (e ? rbfs_strerror(e) : "ok"));
}

void fdrvfix_work(void) {
    if ((busy || ((!want_load) && (!want_save))))
        return;
    busy = true;
    const bool fb = vga_fb_visible();
    if (fb)
        vga_set_fb_visible(
            false);  // S: の読み書きの間は FB を隠す（settings.c と同じ）
    if (want_load) { // 読み直しが先（書き足しは読んだ表に対して出し直される）
        load(); // 読み終えるまで want_load を下ろさない（その間の書き足しを止める）
        want_load = false;
        want_save = false;
        unsigned n = 0;
        for (unsigned i = 0; (FX && (i < FDRVFIX_ROWS)); (i++))
            if (FX[i].letter)
                n++;
        printf("[drvfix] %u rows (%u enabled) from %s\n", n, n_on(), CFG_PATH);
    } else if (want_save) {
        want_save = false;
        save();
    }
    rbfs_finish();
    if (fb)
        vga_set_fb_visible(true);
    busy = false;
}

static void reindex(void) {
    on_cnt = 0;
    on_mask = 0;
    for (unsigned i = 0; (FX && (i < FDRVFIX_ROWS)); (i++)) {
        if (((!FX[i].letter) || (!FX[i].on)))
            continue;
        if ((on_cnt < FDRVFIX_ON_MAX))
            on_rows[(on_cnt++)] = (uint8_t)i;
        if (((FX[i].letter >= 'A') && (FX[i].letter <= 'Z')))
            on_mask |= ((1u << (FX[i].letter - 'A')));
    }
}

bool fdrvfix_reserved(char letter) {
    letter = up(letter);
    return ((((letter >= 'A') && (letter <= 'Z')) &&
             ((on_mask >> (letter - 'A')) & 1u)));
}

// 同じ機器か: シリアルがあればシリアルで、無ければ（まだ読んでいない NULL も）容量で
static bool same_dev(const fdrvfix_t *f, uint8_t kind, uint16_t vid,
                     uint16_t pid, const char *serial, uint32_t blocks) {
    if ((((f->kind != kind) || (f->vid != vid)) || (f->pid != pid)))
        return false;
    if ((serial && (f->serial[0] || serial[0])))
        return (!strcmp(f->serial, serial));
    return ((f->blocks == blocks));
}

int fdrvfix_find(uint8_t kind, uint16_t vid, uint16_t pid, const char *serial,
                 uint32_t blocks, uint8_t part) {
    for (unsigned i = 0; (FX && (i < FDRVFIX_ROWS)); (i++))
        if (((FX[i].letter && (FX[i].part == part)) &&
             same_dev((&FX[i]), kind, vid, pid, serial, blocks)))
            return (int)i;
    return -1;
}

char fdrvfix_match(uint8_t kind, uint16_t vid, uint16_t pid, const char *serial,
                   uint32_t blocks, uint8_t part) {
    const fdrvfix_t *best = NULL;
    for (unsigned j = 0; (FX && (j < on_cnt)); (j++)) { // 有効な行だけ（索引）
        const fdrvfix_t *f = (&FX[on_rows[j]]);
        if ((((!f->letter) || (!f->on)) ||
             (!same_dev(f, kind, vid, pid, serial, blocks))))
            continue;
        if ((f->part == part))
            return f->letter;
        // 区画を調べている途中（part = ANY）: その機器のいちばん若い区画の文字を仮に
        if (((part == FDRVFIX_PART_ANY) && ((!best) || (f->part < best->part))))
            best = f;
    }
    return ((best ? best->letter : 0));
}

void fdrvfix_note(const fdrvfix_t *f) {
    if (((want_load || busy) || (!table())))
        return; // 読み終えてから（読む前・読んでいる間に足すと、読んだ行が捨てられる）
    if ((fdrvfix_find(f->kind, f->vid, f->pid, f->serial, f->blocks, f->part) >=
         0))
        return;
    for (unsigned i = 0; (i < FDRVFIX_ROWS); (i++))
        if ((!FX[i].letter)) {
            FX[i] = (*f);
            FX[i].on = false;
            FX[i].letter = up(f->letter);
            reindex();
            want_save = true;
            printf(
                "[drvfix] noted %c: %04X:%04X part %d serial \"%s\" (disabled)\n",
                FX[i].letter, f->vid, f->pid,
                ((f->part == FDRVFIX_PART_ANY) ? -1 : (int)f->part), f->serial);
            return;
        }
}

int fdrvfix_enable(unsigned i, bool on, char letter) {
    if ((((!FX) || (i >= FDRVFIX_ROWS)) || (!FX[i].letter)))
        return -3;
    const char L = ((letter ? up(letter) : FX[i].letter));
    if (on) {
        if (((!FX[i].on) && (n_on() >= FDRVFIX_ON_MAX)))
            return -1;
        for (unsigned k = 0; (k < FDRVFIX_ROWS); (k++))
            if ((((k != i) && (FX[k].letter == L)) && FX[k].on))
                return -2;
    }
    if (busy)
        return -3; // 読み書きの最中
    FX[i].on = on;
    FX[i].letter = L;
    reindex();
    want_save = true;
    return 0;
}
