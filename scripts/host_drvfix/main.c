// ドライブ文字の固定の表（src/filer/fdrvfix.c）をホストで試す（2026-11-16、scripts/test_drvfix.py）。
// ファイルの口は 1 つのファイル（DriveLetters.cfg）だけを持つ代わり。読む途中にファイラーの画面の仕事が回るのをまねて、
// rbfs_read の中から書き足し（fdrvfix_note）を呼ぶ
#include "filer/fdrvfix.h"
#include "ruby/rbfs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char file[8192]; static uint32_t flen; static bool exists;
static void (*during_read)(void);
const char *rbfs_strerror(rbfs_err_t e) { return e ? "error" : "ok"; }
rbfs_err_t rbfs_stat(const char *p, bool *d, uint32_t *s) { (void)p; if (!exists) return RBFS_ENOENT; *d = false; *s = flen; return RBFS_OK; }
rbfs_err_t rbfs_read(const char *p, uint8_t *b, uint32_t n, uint32_t *got) {
    (void)p; if (during_read) during_read();
    memcpy(b, file, n < flen ? n : flen); *got = n < flen ? n : flen; return RBFS_OK;
}
rbfs_err_t rbfs_write(const char *p, const uint8_t *b, uint32_t n) { (void)p; memcpy(file, b, n); flen = n; file[n] = 0; exists = true; return RBFS_OK; }
void rbfs_finish(void) {}

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("NG %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
enum { K_MSC = 0, K_FDD = 1, K_CD = 2 };

static fdrvfix_t dev(char L, uint8_t kind, uint16_t vid, uint16_t pid, uint8_t part, uint32_t blocks, const char *ser) {
    fdrvfix_t f; memset(&f, 0, sizeof f);
    f.letter = L; f.kind = kind; f.vid = vid; f.pid = pid; f.part = part; f.blocks = blocks;
    snprintf(f.serial, sizeof f.serial, "%s", ser);
    return f;
}
static void reload(void) { fdrvfix_start(); fdrvfix_work(); }
static void flush(void) { while (fdrvfix_want()) fdrvfix_work(); }
static unsigned rows(void) { unsigned n = 0; for (unsigned i = 0; i < FDRVFIX_ROWS; i++) { const fdrvfix_t *f = fdrvfix_at(i); if (f && f->letter) n++; } return n; }
static int row_of(const fdrvfix_t *f) { return fdrvfix_find(f->kind, f->vid, f->pid, f->serial, f->blocks, f->part); }
static void noted_during_read(void) { fdrvfix_t f = dev('Z', K_MSC, 0x1234, 0x5678, 0, 999, "LATE"); fdrvfix_note(&f); }

int main(void) {
    // 1. 何も無い -> 書き足し -> 書く
    reload();
    CHECK(rows() == 0, "rows %u", rows());
    fdrvfix_t a0 = dev('A', K_MSC, 0x152D, 0x0578, 0, 78140160, "0000000000080");
    fdrvfix_t a1 = dev('B', K_MSC, 0x152D, 0x0578, 1, 78140160, "0000000000080");
    fdrvfix_t cd = dev('E', K_CD, 0x1132, 0x4511, FDRVFIX_PART_ANY, 300000, "");
    fdrvfix_note(&a0); fdrvfix_note(&a1); fdrvfix_note(&cd); fdrvfix_note(&a0);   // 同じ行は 1 つ
    flush();
    CHECK(rows() == 3, "rows after note %u", rows());
    CHECK(strstr(file, "0 A msc 152D:0578 0 78140160 0000000000080\n") && strstr(file, "0 E cd 1132:4511 - 300000\n"), "file:\n%s", file);
    // 2. 読み直しても同じ。無効の行は文字を固定しない
    reload();
    CHECK(rows() == 3, "rows after reload %u", rows());
    CHECK(!fdrvfix_match(K_MSC, 0x152D, 0x0578, "0000000000080", 78140160, 0), "disabled row should not fix");
    CHECK(!fdrvfix_reserved('A'), "disabled letter should not be reserved");
    // 3. 有効にする（文字を決めて）
    CHECK(fdrvfix_enable((unsigned)row_of(&a0), true, 'K') == 0, "enable K");
    flush(); reload();
    CHECK(fdrvfix_match(K_MSC, 0x152D, 0x0578, "0000000000080", 78140160, 0) == 'K', "match K");
    CHECK(fdrvfix_reserved('K') && fdrvfix_reserved('k'), "K reserved");
    CHECK(fdrvfix_match(K_MSC, 0x152D, 0x0578, NULL, 78140160, 0) == 'K', "serial not read yet: provisional by capacity");
    CHECK(!fdrvfix_match(K_MSC, 0x152D, 0x0578, "OTHER", 78140160, 0), "another serial must not match");
    CHECK(fdrvfix_match(K_MSC, 0x152D, 0x0578, "0000000000080", 78140160, FDRVFIX_PART_ANY) == 'K', "partitions being scanned: lowest part");
    CHECK(!fdrvfix_match(K_MSC, 0x152D, 0x0578, "0000000000080", 78140160, 1), "part 1 is not enabled");
    // シリアルの無い機器は容量で
    CHECK(fdrvfix_enable((unsigned)row_of(&cd), true, 0) == 0, "enable cd at E");
    CHECK(fdrvfix_match(K_CD, 0x1132, 0x4511, "", 300000, FDRVFIX_PART_ANY) == 'E', "cd by capacity");
    CHECK(!fdrvfix_match(K_CD, 0x1132, 0x4511, "", 300001, FDRVFIX_PART_ANY), "another capacity must not match");
    // 4. 文字のぶつかり
    CHECK(fdrvfix_enable((unsigned)row_of(&a1), true, 'k') == -2, "letter K is taken");
    // 5. 有効は 8 つまで
    for (unsigned i = 0; i < 8; i++) { fdrvfix_t d = dev('A', K_MSC, 0x0BC2, (uint16_t)(0x2300 + i), 0, 1000 + i, "S"); fdrvfix_note(&d); }
    flush();
    int en = 2; unsigned refused = 0;
    for (unsigned i = 0; i < 8; i++) {
        fdrvfix_t d = dev('A', K_MSC, 0x0BC2, (uint16_t)(0x2300 + i), 0, 1000 + i, "S");
        const int r = fdrvfix_enable((unsigned)row_of(&d), true, (char)('L' + i));
        if (r == 0) en++; else if (r == -1) refused++;
    }
    CHECK(en == 8 && refused == 2, "enabled %d refused %u", en, refused);
    flush();
    // 6. 手で書いたファイル: 9 つ目の有効・文字のぶつかりは無効として読む
    strcat(file, "1 X msc 9999:0001 0 5 HAND1\n1 K msc 9999:0002 0 6 HAND2\n");
    flen = (uint32_t)strlen(file);
    reload();
    unsigned on = 0; for (unsigned i = 0; i < FDRVFIX_ROWS; i++) { const fdrvfix_t *f = fdrvfix_at(i); if (f && f->letter && f->on) on++; }
    CHECK(on == 8, "enabled after hand edit %u (9th and the duplicate K must be read as disabled)", on);
    CHECK(fdrvfix_match(K_MSC, 0x152D, 0x0578, "0000000000080", 78140160, 0) == 'K', "K still belongs to the first row");
    // 7. 無効に戻す
    CHECK(fdrvfix_enable((unsigned)row_of(&a0), false, 0) == 0 && !fdrvfix_reserved('K'), "disable K");
    flush();
    // 8. 読み直しの途中の書き足しで、読んだ行が捨てられない（2026-11-16 に実機で見つけた）
    unsigned before = rows(), on_before = 0;
    for (unsigned i = 0; i < FDRVFIX_ROWS; i++) { const fdrvfix_t *f = fdrvfix_at(i); if (f && f->letter && f->on) on_before++; }
    during_read = noted_during_read;
    reload();
    during_read = NULL;
    unsigned on_after = 0; for (unsigned i = 0; i < FDRVFIX_ROWS; i++) { const fdrvfix_t *f = fdrvfix_at(i); if (f && f->letter && f->on) on_after++; }
    CHECK(rows() == before && on_after == on_before, "rows %u -> %u, enabled %u -> %u (a note during the reload must not replace the file's rows)", before, rows(), on_before, on_after);
    fdrvfix_t late = dev('Z', K_MSC, 0x1234, 0x5678, 0, 999, "LATE");
    fdrvfix_note(&late); flush();
    CHECK(row_of(&late) >= 0 && rows() == before + 1, "a note after the reload is kept");
    printf(fails ? "NG (%d)\n" : "OK\n", fails);
    return fails ? 1 : 0;
}
