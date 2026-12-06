// 知らせの窓の文を日本語にする（2026-10-24 ユーザー指示: ポップアップの文は日本語に）。説明は fja.h
// ファイラーと下の層（fs・usbfat・ZMODEM・PNG など）の知らせは英語のまま作り、ログにもそのまま出す。窓に出すときだけここで直す。
// 1. 文そのものの表（phrase）、2. 「頭: 残り」の頭の表（prefix）と残りを 1 から、3. 決まった書き出しの文（pattern、後ろは名前など）、
// 4. 「(123 bytes)」などの言い換え。どれにも当たらなければ元のまま出す（日本語で作った知らせもそのまま通る）
#include "filer/fja.h"
#include <stdio.h>
#include <string.h>
#if __has_include("pico.h")
#include "pico.h"
#endif

// 表はフラッシュに（2026-11-07、約 2KB の SRAM が空く）。引くのは窓に知らせを出すとき（アプリ時間）だけで、文字列ももとからフラッシュ。
// ホスト試験にはフラッシュの区別が無いので、何もしない定義にする（timing.c と同じ）
#ifndef __in_flash
#define __in_flash(group)
#endif

static const pair_t __in_flash("fja") phrase[] = {
    // ファイラー
    {"the drive went away", "ドライブが外れました"},
    {"S: check: wait -- a file is being read or written",
     "S: の検査: ファイルの読み書きが終わるまで待ってください"},
    {"S: check: the drive is busy or not ready",
     "S: の検査: S: が使用中か、準備ができていません"},
    {"reading the partitions again...", "区画を読み直しています..."},
    {"could not open the volume (no memory?)",
     "ボリュームを開けません（メモリが足りない？）"},
    {"opening the volume...", "ボリュームを開いています..."},
    {"no memory for the file list", "一覧のためのメモリが足りません"},
    {"reading the directory... (retrying)",
     "フォルダを読んでいます...（やり直し）"},
    {"could not read the directory", "フォルダを読めません"},
    {"reading the directory...", "フォルダを読んでいます..."},
    {"the drive did not answer -- reading the partitions again",
     "ドライブが答えません。区画を読み直します"},
    {"could not read the directory (not FAT12/16/32?)",
     "フォルダを読めません（FAT12/16/32 でない？）"},
    {"too many entries -- showing the first ones",
     "項目が多すぎるので、初めのほうだけ表示します"},
    {"no file system found on this partition",
     "この区画にファイルシステムが見つかりません"},
    {"the path is too long", "パスが長すぎます"},
    {"joining...", "つないでいます..."},
    {"splitting...", "分けています..."},
    {"renaming...", "名前を変えています..."},
    {"creating the folder...", "フォルダを作っています..."},
    {"creating the file...", "ファイルを作っています..."},
    {"deleting...", "消しています..."},
    {"writing the attributes...", "属性を書いています..."},
    {"the drive is busy", "ドライブが塞がっています"},
    {"busy", "塞がっています"},
    {"nothing for this item (ContextMenu.cfg)",
     "この項目に出す操作がありません（ContextMenu.cfg）"},
    {"bad command in ContextMenu.cfg",
     "ContextMenu.cfg の操作の書き方が違います"},
    {"unknown action in ContextMenu.cfg",
     "ContextMenu.cfg に知らない操作があります"},
    {"choose files or folders", "ファイルかフォルダを選んでください"},
    {"choose files or folders (not \"..\")",
     "ファイルかフォルダを選んでください（\"..\" 以外）"},
    {"stop the CD first", "先に CD を止めてください"},
    {"the CD cannot be changed (copy instead)",
     "CD は書き換えられません（コピーを使ってください）"},
    {"a system folder cannot be moved", "システムのフォルダは動かせません"},
    {"no drive can be written (FAT / exFAT / NTFS only)",
     "書き込めるドライブがありません（FAT・exFAT・NTFS だけ）"},
    {"the drive is gone", "ドライブがなくなりました"},
    {"nothing chosen", "何も選んでいません"},
    {"nothing selected", "何も選んでいません"},
    {"could not start", "始められません"},
    {"could not open", "開けません"},
    {"only on a FAT / exFAT / NTFS drive",
     "FAT・exFAT・NTFS のドライブでだけできます"},
    {"no name", "名前がありません"},
    {"that name already exists", "同じ名前があります"},
    {"could not start (bad name or the drive is busy)",
     "始められません（名前が正しくないか、ドライブが塞がっています）"},
    {"could not start (the drive is busy)",
     "始められません（ドライブが塞がっています）"},
    {"the name cannot have / or \\ (only inside this folder)",
     "名前に / と \\ は使えません（同じフォルダの中だけ）"},
    {"the name is the same", "名前が同じです"},
    {"the item is read-only (A to change)",
     "読み出し専用です（A で変えられます）"},
    {"choose a .rb file on a writable drive",
     "書き込めるドライブの .rb ファイルを選んでください"},
    {"choose a .rb file", ".rb ファイルを選んでください"},
    {"the drive is read-only", "ドライブは読み出し専用です"},
    {"choose a folder on a writable drive",
     "書き込めるドライブのフォルダを選んでください"},
    {"wait a moment", "少し待ってください"},
    {"choose a file", "ファイルを選んでください"},
    {"choose a file or folder", "ファイルかフォルダを選んでください"},
    {"this drive cannot be written", "このドライブには書けません"},
    {"an archive job is already running", "書庫の処理が走っています"},
    {"no PSRAM for the archive task", "書庫の処理の PSRAM が足りません"},
    {"could not start the archive task", "書庫の処理を始められません"},
    {"too many items (32 at most)", "項目が多すぎます（32 個まで）"},
    {"nothing to compress", "圧縮するものがありません"},
    {"no name (or the name has / or \\)",
     "名前がありません（または / か \\ が入っています）"},
    {"32 items at most (mark fewer, or put them in a folder)",
     "32 個までです（印を減らすか、フォルダにまとめてください）"},
    {"choose a file (not a folder)",
     "ファイルを選んでください（フォルダでなく）"},
    {"choose a .001 file", ".001 のファイルを選んでください"},
    {"choose the .001 file", ".001 のファイルを選んでください"},
    {"put the IWAD in a DoomFiles or Doom2Files folder",
     "IWAD は DoomFiles か Doom2Files のフォルダに置いてください"},
    {"DoomFiles takes freedoom1 / doom / doomu / doom1.wad",
     "DoomFiles に置けるのは freedoom1 / doom / doomu / doom1.wad です"},
    {"Doom2Files takes freedoom2 / doom2 / plutonia / tnt.wad",
     "Doom2Files に置けるのは freedoom2 / doom2 / plutonia / tnt.wad です"},
    {"put the game files on external storage, not S:",
     "ゲームのファイルは S: でなく外部のストレージに置いてください"},
    {"the IWAD must be on a FAT / exFAT / NTFS drive (not a CD)",
     "IWAD は FAT・exFAT・NTFS のドライブに置いてください（CD は不可）"},
    {"still working", "まだ処理しています"},
    {"an image is loading", "画像を読んでいます"},
    {"no framebuffer", "FB がありません"},
    {"half brightness works only in RGB555",
     "明るさを半分にするのは RGB555 のときだけです"},
    {"clearing...", "消しています..."},
    {"halving the brightness...", "明るさを半分にしています..."},
    {"that is a data track", "データのトラックです"},
    {"wait -- a file is being written",
     "ファイルを書いているので待ってください"},
    {"only floppy / LS-120 / CD drives",
     "フロッピー・LS-120・CD のドライブだけです"},
    {"requested", "頼みました"},
    {"reading the disc...", "ディスクを読んでいます..."},
    {"stopping...", "止めています..."},
    {"opening...", "開いています..."},
    {"done", "終わりました"},
    // 下の層の理由
    {"no memory", "メモリが足りません"},
    {"already open", "もう開いています"},
    {"already running", "もう動いています"},
    {"already saving", "もう保存しています"},
    {"already playing", "もう鳴らしています"},
    {"no such drive", "そのドライブはありません"},
    {"no PSRAM", "PSRAM が足りません"},
    {"no PSRAM for the file", "ファイルを置く PSRAM が足りません"},
    {"no PSRAM for the line index", "行の索引を置く PSRAM が足りません"},
    {"no PSRAM for the terminal", "端末を置く PSRAM が足りません"},
    {"no memory (PSRAM)", "メモリ（PSRAM）が足りません"},
    {"no memory (32KB SRAM)", "メモリ（SRAM 32KB）が足りません"},
    {"no memory for the buffer", "受け場のメモリが足りません"},
    {"no memory for the image buffers", "画像の受け場のメモリが足りません"},
    {"no memory for the read buffer", "読み出しの受け場のメモリが足りません"},
    {"no room for the work memory (close the lowres plane?)",
     "作業のメモリが取れません"},
    {"no framebuffer page", "FB のページがありません"},
    {"too large (4 MB at most)", "大きすぎます（4MB まで）"},
    {"the file is too large (1 MB at most)",
     "ファイルが大きすぎます（1MB まで）"},
    {"the file is too large (1 MB max)", "ファイルが大きすぎます（1MB まで）"},
    {"too large for an SMF (1MB at most)",
     "SMF としては大きすぎます（1MB まで）"},
    {"the file is empty", "ファイルが空です"},
    {"could not open the file", "ファイルを開けません"},
    {"could not read the file", "ファイルを読めません"},
    {"could not open the volume", "ボリュームを開けません"},
    {"could not open the destination (no memory?)",
     "行き先を開けません（メモリが足りない？）"},
    {"could not read the root folder", "ルートのフォルダを読めません"},
    {"could not start the task", "タスクを始められません"},
    {"could not start writing (bad name or busy)",
     "書き始められません（名前が正しくないか、塞がっています）"},
    {"another volume is open (busy)",
     "ほかのボリュームが開いています（塞がっています）"},
    {"a copy is running", "コピーの途中です"},
    {"a folder cannot go into itself",
     "フォルダをそれ自身の中へは入れられません"},
    {"that is the same folder", "同じフォルダです"},
    {"this drive cannot be changed (read only)",
     "このドライブは書き換えられません（読み出し専用）"},
    {"the drive is not writable", "ドライブに書き込めません"},
    {"the part size must be a multiple of 512",
     "分ける大きさは 512 の倍数にしてください"},
    {"files of 4 GB or more are not supported",
     "4GB 以上のファイルは扱えません"},
    {"bad path", "パスが正しくありません"},
    {"bad file name", "ファイルの名前が正しくありません"},
    {"the font ROM is not there", "フォント ROM がありません"},
    {"the sound is not open", "音が開いていません"},
    {"no such channel", "そのチャンネルはありません"},
    {"the sequencer is busy", "シーケンサーが塞がっています"},
    {"not enough PSRAM for the song", "曲を置く PSRAM が足りません"},
    {"not a standard MIDI file (no MThd)", "SMF ではありません（MThd がない）"},
    {"no tracks", "トラックがありません"},
    {"a track is broken (MTrk)", "トラックが壊れています（MTrk）"},
    {"SMPTE time division is not supported", "SMPTE の時間の単位は扱えません"},
    {"SMF format 2 is not supported (0 and 1 only)",
     "SMF のフォーマット 2 は扱えません（0 と 1 だけ）"},
    {"not a Bulk-Only drive", "Bulk-Only のドライブではありません"},
    {"not an optical drive", "光学ドライブではありません"},
    {"a system folder cannot be deleted or renamed",
     "システムのフォルダは消せません・名前を変えられません"},
    {"no media in the drive", "媒体が入っていません"},
    {"becoming ready", "準備しています"},
    {"not ready", "準備ができていません"},
    {"media changed", "媒体が替わりました"},
    {"medium error", "媒体の誤り"},
    {"illegal request", "受け付けられない頼み"},
    // ファイルシステム（fs・usbfat）
    {"a bad directory entry", "フォルダの項目が壊れています"},
    {"a directory on the way does not exist", "途中のフォルダがありません"},
    {"a file has that name", "同じ名前のファイルがあります"},
    {"a folder has that name", "同じ名前のフォルダがあります"},
    {"a name on the way is not a directory",
     "途中の名前がフォルダではありません"},
    {"cancelled", "取りやめました"},
    {"could not mount", "マウントできません"},
    {"could not start a read", "読み出しを始められません"},
    {"could not start a write", "書き込みを始められません"},
    {"is a directory", "フォルダです"},
    {"that is a directory", "フォルダです"},
    {"no clusters", "クラスタがありません"},
    {"no room for the cluster list", "クラスタの並びを置く場所がありません"},
    {"no such file or directory", "そのファイルかフォルダはありません"},
    {"no such file", "そのファイルはありません"},
    {"no volume", "ボリュームがありません"},
    {"not NTFS", "NTFS ではありません"},
    {"not exFAT", "exFAT ではありません"},
    {"not a directory", "フォルダではありません"},
    {"not found", "見つかりません"},
    {"read error", "読み出しの誤り"},
    {"write error", "書き込みの誤り"},
    {"reading the FAT failed", "FAT を読めません"},
    {"the cluster chain is shorter than the file",
     "クラスタの鎖がファイルより短い"},
    {"the directory is not empty", "フォルダが空ではありません"},
    {"the disk is full", "ディスクがいっぱいです"},
    {"the drive did not answer", "ドライブが答えません"},
    {"the file is read-only", "ファイルは読み出し専用です"},
    {"the file is too fragmented", "ファイルが細切れすぎます"},
    {"the file is too large (4GB)", "ファイルが大きすぎます（4GB）"},
    {"the new name already exists", "新しい名前のものがもうあります"},
    {"the root directory is full", "ルートのフォルダがいっぱいです"},
    {"too many files with the same short name",
     "同じ短い名前のファイルが多すぎます"},
    // Ruby・ファイルの誤り（rbfs_strerror）
    {"No such file or directory", "そのファイルかフォルダはありません"},
    {"File exists", "もうあります"},
    {"Permission denied", "許されていません（読み出し専用など）"},
    {"Directory not empty", "フォルダが空ではありません"},
    {"Not a directory", "フォルダではありません"},
    {"Is a directory", "フォルダです"},
    {"Read-only file system", "読み出し専用のドライブです"},
    {"No space left on device", "空きがありません"},
    {"Input/output error", "読み書きの誤り"},
    {"Not supported on this drive", "このドライブではできません"},
    {"Invalid path", "パスが正しくありません"},
    {"Out of memory", "メモリが足りません"},
    {"No such drive", "そのドライブはありません"},
    // ZMODEM・画面の写し
    {"stopped", "止めました"},
    {"cancelled (not enough free space)", "やめました（空きが足りない）"},
    {"could not count the free space", "空きを数えられません"},
    {"the receiver cancelled", "受け手が取りやめました"},
    {"no receiver (run rz on the PC)",
     "受け手がいません（PC で rz を走らせてください）"},
    {"the console UART is in use", "コンソールの UART が使われています"},
    {"the screen mode changed", "画面モードが変わりました"},
    {"the lines did not come (is the display running?)",
     "ラインが届きません（表示は動いていますか？）"},
};

// 「頭: 残り」の頭
static const pair_t __in_flash("fja") prefix[] = {
    {"copy", "コピー"},
    {"move", "移動"},
    {"delete", "削除"},
    {"rename", "名前の変更"},
    {"attributes", "属性"},
    {"new file", "新しいファイル"},
    {"new folder", "新しいフォルダ"},
    {"image", "画像"},
    {"mrbc", "コンパイル"},
    {"ruby", "Ruby"},
    {"viewer", "ビュアー"},
    {"edit", "エディタ"},
    {"IDENTIFY", "素性"},
    {"ZMODEM", "ZMODEM"},
    {"ZMODEM receive", "ZMODEM の受け取り"},
    {"ZMODEM send", "ZMODEM の送り"},
    {"split", "分割"},
    {"join", "分離ファイルの結合"},
    {"Doom", "Doom"},
    {"SMF", "SMF"},
    {"CD", "CD"},
    {"FB", "FB"},
    {"Eject", "取り出し"},
    {"reboot", "再起動"},
    {"license", "ライセンス"},
    {"menu", "メニュー"},
    {"clock", "時計"},
    {"ADC in", "ADC の入力"},
    {"screen -> PNG", "画面の写し"},
    {"FB -> PNG", "FB の保存"},
    {"could not open the volume", "ボリュームを開けません"},
    {"archive", "書庫"},
    {"compress", "圧縮"},
    {"render", "WAV 書き出し"},
};

// 決まった書き出しの文: 後ろ（名前など）は %s のまま
static const pair_t __in_flash("fja") pattern[] = {
    {"received ", "受け取りました: %s"},
    {"sent ", "送りました: %s"},
    {"saved ", "保存しました: %s"},
    {"created ", "作りました: %s"},
    {"renamed to ", "名前を変えました: %s"},
    {"deleted ", "消しました: %s"},
    {"changed ", "変えました: %s"},
    {"joined ", "つなぎました: %s"},
    {"split ", "分けました: %s"},
    {"could not create ", "作れません: %s"},
    {"could not delete ", "消せません: %s"},
    {"could not rename to ", "名前を変えられません: %s"},
    {"could not change ", "変えられません: %s"},
    {"could not read ", "読めません: %s"},
    {"could not write ", "書けません: %s"},
    {"could not copy ", "写せません: %s"},
    {"could not make ", "作れません: %s"},
    {"could not remove the folder ", "フォルダを消せません: %s"},
    {"could not remove ", "消せません: %s"},
    {"no memory for ", "メモリが足りません: %s"},
    {"too many errors while sending ", "誤りが多すぎて送れません: %s"},
    {"the receiver did not take ", "受け手が受け取りませんでした: %s"},
    {"the receiver skipped ", "受け手が飛ばしました: %s"},
    {"FB page ", "FB のページ %s"},
};

// 「(123 bytes)」などの言い換え（言葉の置き換え。後ろから順に）
static const pair_t __in_flash("fja") words[] = {
    {" bytes each)", " バイトずつ）"},
    {" bytes)", " バイト）"},
    {" KB)", " KB）"},
    {" parts into ", " 個を 1 つに: "},
    {" parts (", " 個に（"},
    {" into ", " を "},
    {": cleared", ": 消しました"},
    {": brightness halved", ": 明るさを半分にしました"},
    {"% read", "% 読んだ"},
    {" rows", " 行"},
    {" -- not supported yet (FAT / exFAT / NTFS only)",
     " はまだ使えません（FAT・exFAT・NTFS だけ）"},
    {" files", " 個のファイル"},
    {" (",
     "（"}, // 最後に: 残った半角の括弧の始まりを全角に（終わりは上の言い換えで全角にしている）
};

#define N_OF(a) (sizeof(a) / sizeof(a)[0])
// 日本語の表（ファームに入っている。2026-10-25 から、ほかの言語はファイルから同じ形の表を読む: fstr.c）
const fja_tables_t fja_ja = {
    {phrase, N_OF(phrase)},
    {prefix, N_OF(prefix)},
    {pattern, N_OF(pattern)},
    {words, N_OF(words)},
};

#include "filer/fja_apps.inc"
const char *
fja_app(const char *en) { // 英語の順（バイトの順）に並べてあるので二分探索
    unsigned lo = 0, hi = N_OF(app_phrase);
    while ((lo < hi)) {
        const unsigned mid = (((lo + hi) / 2u));
        const int c = strcmp(en, app_phrase[mid].en);
        if ((!c))
            return app_phrase[mid].ja;
        if ((c < 0))
            hi = mid;
        else
            lo = ((mid + 1u));
    }
    return NULL;
}

static const char *find(const fja_tab_t *t, const char *en, size_t len) {
    for (unsigned i = 0; (i < t->n); (i++))
        if (((strlen(t->t[i].en) == len) && (!strncmp(t->t[i].en, en, len))))
            return t->t[i].ja;
    return NULL;
}

static void replace_words(const fja_tables_t *T, char *s, unsigned n) {
    char tmp[FJA_MAX];
    for (unsigned i = 0; (i < T->words.n); (i++)) {
        const pair_t *w = (&T->words.t[i]);
        const char *p = strstr(s, w->en);
        if ((!p))
            continue;
        snprintf(tmp, sizeof tmp, "%.*s%s%s", (int)(p - s), s, w->ja,
                 (p + strlen(w->en)));
        snprintf(s, n, "%s", tmp);
    }
}

// en の 1 つの文（頭なし）を直す
static void one(const fja_tables_t *T, const char *en, char *out, unsigned n) {
    const char *j = find((&T->phrase), en, strlen(en));
    if (j) {
        snprintf(out, n, "%s", j);
        return;
    }
    for (unsigned i = 0; (i < T->pattern.n); (i++)) {
        const pair_t *pt = (&T->pattern.t[i]);
        const size_t l = strlen(pt->en);
        if ((!strncmp(en, pt->en, l))) {
            const char *rest = ((en + l));
            char tail[FJA_MAX * 2u];
            const char *c = strrchr(rest, ':'); // 「名前: 理由」なら理由も直す
            if ((c && (c[1] == ' '))) {
                char why[FJA_MAX];
                one(T, (c + 2), why, sizeof why);
                snprintf(tail, sizeof tail, "%.*s: %s", (int)(c - rest), rest,
                         why);
            } else
                snprintf(tail, sizeof tail, "%s", rest);
            const char *pc = strstr(
                pt->ja,
                "%s"); // 形は %s を 1 つだけ（読み込むときに確かめてある）
            if (pc)
                snprintf(out, n, "%.*s%s%s", (int)(pc - pt->ja), pt->ja, tail,
                         (pc + 2));
            else
                snprintf(out, n, "%s", pt->ja);
            replace_words(T, out, n);
            return;
        }
    }
    snprintf(out, n, "%s", en);
    replace_words(T, out, n);
}

void fja_with(const fja_tables_t *T, const char *en, char *out, unsigned n) {
    if ((!n))
        return;
    const char *c = strstr(en, ": ");
    if (c) { // 「頭: 残り」
        const char *p = find((&T->prefix), en, (size_t)(c - en));
        if (p) {
            char rest[FJA_MAX];
            one(T, (c + 2), rest, sizeof rest);
            snprintf(out, n, "%s: %s", p, rest);
            return;
        }
    }
    one(T, en, out, n);
}
void fja(const char *en, char *out, unsigned n) {
    fja_with((&fja_ja), en, out, n);
}
