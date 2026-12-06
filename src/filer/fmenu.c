// コンテキストメニューの設定（2026-11-14、ユーザー指示: メニューの中身を S: の設定ファイルで決める。拡張子ごとの項目を 1 つのファイルに）。
// 表は PSRAM（ファイラーのアプリ時間と長い仕事だけが触る）。読むのは起動と F5 のとき（fassoc.c と同じ段取り）
#include "filer/fmenu.h"
#include "mem/vmem.h"
#include "ruby/rbfs.h"
#include "video/vga.h"
#include "pico.h" // __in_flash

#include <stdio.h>
#include <string.h>

#define CFG_PATH "S:/SystemSettings/ContextMenu.cfg"
#define CFG_MAX 8192u
#define MAX_ROWS 112u

static const char __in_flash("fmenu")
    DEFAULT_CFG[] = // 起動のときに 1 回だけ読む（SRAM に置かない）
    "# コンテキストメニュー（ファイラーでメニューキーか Ctrl+Enter。上下で選ぶ、Enter で決定、ESC でやめる。2026-11-14）\n"
    "# 書き方: 拡張子[,拡張子...] : 表示する名前 = 操作\n"
    "#   拡張子: * = どのファイルにも、/ = フォルダ。大文字小文字は区別しない\n"
    "#   操作（組み込み）: @open 開く（Enter と同じ） @view テキストで見る @hex 16 進で見る @edit 編集\n"
    "#     @copy コピー @move 移動 @rename 名前を変える @delete 削除 @attr 属性 @send PC へ送る（ZMODEM）\n"
    "#     @wav VGM を WAV に書き出す @compile .rb を .mrb に @split 分割 @join 結合\n"
    "#     @arclist 書庫の中を見る @extract 書庫を展開（書庫の名前のフォルダへ）\n"
    "#     @tracker トラッカーで開く（.sgt / .smf / .mid）\n"
    "#     @zip @7z @tgz @tbz2 @txz 圧縮（印の付いた項目、無ければカーソルの項目を 1 つの書庫に。名前を打つ）\n"
    "#   操作（プログラム）: .sgx / .rb / .mrb / .bas / .sgb の絶対パスか名前だけ（S:/bin から）と引数\n"
    "#     引数: %f = 選んだファイルの絶対パス、%d = そのフォルダ、%n = ファイルの名前、%% = %（4 つまで）\n"
    "#     頭の印（2026-11-16、PC-98 の FD に倣う）: ? = 走らせる前にコマンドの行を窓に出して打ち直す（Enter で走らせる、ESC でやめる）\n"
    "#       ! = ファイラーの画面を残し、その上の窓で進み具合（%・経過・残り・出力の大きさ）を見ながら走らせる（.sgx だけ）。?! と重ねてよい\n"
    "#   上から順に並ぶ（1 つの窓に 18 個まで）。同じ操作が 2 度当たったら先の行だけを出す\n"
    "#   直したら Ctrl+R で読み直す。行の頭の # は注釈\n"
    "mid,smf : 再生 = @open\n"
    "mid,smf,sgt : トラッカーで開く = @tracker\n"
    "mid,smf : VGZ に変換 (smf2vgm) = ! S:/bin/smf2vgm.sgx %f\n"
    "mid,smf : VGZ に変換 (引数を指定) = ?! S:/bin/smf2vgm.sgx %f\n"
    "vgm,vgz : 再生 = @open\n"
    "vgm,vgz : MP3 に変換 (320kbps) = ! S:/bin/wav2mp3.sgx %f\n"
    "vgm,vgz : MP3 に変換 (引数を指定) = ?! S:/bin/wav2mp3.sgx %f --bitrate 320\n"
    "vgm,vgz : WAV に書き出す (96kHz/24bit) = @wav\n"
    "sid : 再生 = S:/bin/sidplay.sgx %f\n"
    "sid : 曲を選んで再生 = ? S:/bin/sidplay.sgx -s 1 %f\n"
    "sid : WAV に書き出す (96kHz/24bit) = ! S:/bin/sidplay.sgx -wav %f\n"
    "sid : MP3 に変換 (320kbps) = ! S:/bin/sidplay.sgx -mp3 %f\n"
    "sid : 中身を見る = S:/bin/sidplay.sgx -info %f\n"
    "mp3,ogg,wav,sgt : 再生 = @open\n"
    "wav : MP3 に変換 (320kbps) = ! S:/bin/wav2mp3.sgx %f\n"
    "wav : MP3 に変換 (引数を指定) = ?! S:/bin/wav2mp3.sgx %f --bitrate 320\n"
    "rb : 実行 = @open\n"
    "rb : コンパイル (.mrb) = @compile\n"
    "mrb,py,bas,sgb,sgx : 実行 = @open\n"
    "ttf,otf,ttc : フォントをインストール = @fontinstall\n"
    "png,jpg,jpeg,gif,tif,tiff : 表示 = @open\n"
    "png : 壁紙に設定 = @wallpaper\n"
    "zip,7z,tar,tgz,tbz,tbz2,txz,tlz,gz,bz2,xz,lzma : 中を見る = @arclist\n"
    "zip,7z,tar,tgz,tbz,tbz2,txz,tlz,gz,bz2,xz,lzma : 展開 = @extract\n"
    "001 : 結合 = @join\n"
    "* : 開く = @open\n"
    "* : テキストで見る = @view\n"
    "* : 16 進で見る = @hex\n"
    "* : 編集 = @edit\n"
    "* : コピー = @copy\n"
    "* : 移動 = @move\n"
    "* : 名前を変える = @rename\n"
    "* : 属性 = @attr\n"
    "* : 削除 = @delete\n"
    "* : 分割 (4MB ずつ) = @split\n"
    "* : PC へ送る (ZMODEM) = @send\n"
    "* : 圧縮 (ZIP) = @zip\n"
    "* : 圧縮 (7z) = @7z\n"
    "* : 圧縮 (tar.gz) = @tgz\n"
    "* : 圧縮 (tar.bz2) = @tbz2\n"
    "* : 圧縮 (tar.xz) = @txz\n"
    "/ : 開く = @open\n"
    "/ : コピー = @copy\n"
    "/ : 移動 = @move\n"
    "/ : 名前を変える = @rename\n"
    "/ : 属性 = @attr\n"
    "/ : 削除 = @delete\n"
    "/ : 圧縮 (ZIP) = @zip\n"
    "/ : 圧縮 (7z) = @7z\n"
    "/ : 圧縮 (tar.gz) = @tgz\n"
    "/ : 圧縮 (tar.bz2) = @tbz2\n"
    "/ : 圧縮 (tar.xz) = @txz\n";

typedef struct {
    char exts[64];
    char label[56];
    char action[200];
} row_t;
static row_t *rows; // PSRAM（MAX_ROWS 行）
static unsigned nrows;
static bool want;

void fmenu_start(void) {
    want = true;
}
bool fmenu_want(void) {
    return want;
}

static bool sp(char c) {
    return (((c == ' ') || (c == '\t')));
}
static char low(char c) {
    return ((((c >= 'A') && (c <= 'Z')) ? (char)(c + 32) : c));
}
static void trim(const char **a, const char **b) {
    while ((((*a) < (*b)) && sp((*(*a)))))
        (*a)++;
    while ((((*b) > (*a)) && (sp((*b)[-1]) || ((*b)[-1] == '\r'))))
        (*b)--;
}

// 1 行: "ext,ext : label = action"
static void parse_line(const char *s, const char *e) {
    while (((s < e) && sp((*s))))
        s++;
    if ((((s >= e) || ((*s) == '#')) || (nrows >= MAX_ROWS)))
        return;
    const char *colon = memchr(s, ':', (size_t)(e - s));
    if ((!colon))
        return;
    const char *eq = memchr((colon + 1), '=', (size_t)((e - colon) - 1));
    if ((!eq))
        return;
    const char *k0 = s, *k1 = colon, *l0 = ((colon + 1)), *l1 = eq,
               *a0 = ((eq + 1)), *a1 = e;
    trim((&k0), (&k1));
    trim((&l0), (&l1));
    trim((&a0), (&a1));
    row_t *r = (&rows[nrows]);
    if ((((k0 >= k1) || (l0 >= l1)) || (a0 >= a1)))
        return;
    if ((((size_t)(l1 - l0) >= sizeof r->label) ||
         ((size_t)(a1 - a0) >= sizeof r->action)))
        return;
    // 拡張子の並び: 空白と頭の . を取り、小文字にして ",a,b," の形に（引くときは ",ext," を探す）
    unsigned o = 0;
    r->exts[(o++)] = ',';
    for (const char *p = k0; ((p < k1) && ((o + 2u) < sizeof r->exts)); (p++)) {
        if ((sp((*p)) || (((*p) == '.') && (r->exts[(o - 1)] == ','))))
            continue;
        r->exts[(o++)] = low((*p));
    }
    if ((r->exts[(o - 1)] != ','))
        r->exts[(o++)] = ',';
    r->exts[o] = 0;
    memcpy(r->label, l0, (size_t)(l1 - l0));
    r->label[(l1 - l0)] = 0;
    memcpy(r->action, a0, (size_t)(a1 - a0));
    r->action[(a1 - a0)] = 0;
    nrows++;
}

void fmenu_work(void) {
    if ((!want))
        return;
    want = false;
    if (((!rows) && (!(rows = pmem_alloc((sizeof(row_t) * MAX_ROWS), 4,
                                         VMEM_HEAP_HIGH, "context menu")))))
        return;
    nrows = 0;
    const bool fb = vga_fb_visible();
    if (fb)
        vga_set_fb_visible(
            false); // S: の読み書きの間は FB を隠す（settings.c と同じ）
    bool dir = false;
    uint32_t size = 0;
    char *buf = pmem_alloc(CFG_MAX, 4, VMEM_HEAP_HIGH, "context menu read");
    if (buf) {
        if ((rbfs_stat(CFG_PATH, (&dir), (&size)) ==
             RBFS_ENOENT)) { // 無ければ見本を書く（そのまま使える）
            const rbfs_err_t e =
                rbfs_write(CFG_PATH, (const uint8_t *)DEFAULT_CFG,
                           (uint32_t)strlen(DEFAULT_CFG));
            printf("[menu] wrote the default %s (%s)\n", CFG_PATH,
                   (e ? rbfs_strerror(e) : "ok"));
            memcpy(buf, DEFAULT_CFG, sizeof DEFAULT_CFG);
        } else {
            uint32_t got = 0;
            if (((dir || (size >= CFG_MAX)) ||
                 rbfs_read(CFG_PATH, (uint8_t *)buf, size, (&got))))
                got = 0;
            buf[got] = 0;
        }
        // 2026-11-17: 書庫の項目（@arclist・@extract・@zip など）が無い古い設定には、その行を後ろに足して書き直す（自分で消したいときは # で）
        if (((!strstr(buf, "@arclist")) &&
             (!strstr(buf, "# 2026-11-17 書庫")))) {
            static const char __in_flash("fmenu") ADD[] =
                "\n# 2026-11-17 書庫（足した。要らなければ行の頭に # を付ける）\n"
                "zip,7z,tar,tgz,tbz,tbz2,txz,tlz,gz,bz2,xz,lzma : 中を見る = @arclist\n"
                "zip,7z,tar,tgz,tbz,tbz2,txz,tlz,gz,bz2,xz,lzma : 展開 = @extract\n"
                "* : 圧縮 (ZIP) = @zip\n"
                "* : 圧縮 (7z) = @7z\n"
                "* : 圧縮 (tar.gz) = @tgz\n"
                "* : 圧縮 (tar.bz2) = @tbz2\n"
                "* : 圧縮 (tar.xz) = @txz\n"
                "/ : 圧縮 (ZIP) = @zip\n"
                "/ : 圧縮 (7z) = @7z\n"
                "/ : 圧縮 (tar.gz) = @tgz\n"
                "/ : 圧縮 (tar.bz2) = @tbz2\n"
                "/ : 圧縮 (tar.xz) = @txz\n";
            const size_t have = strlen(buf);
            if (((have + sizeof ADD) < CFG_MAX)) {
                memcpy((buf + have), ADD, sizeof ADD);
                const rbfs_err_t e = rbfs_write(CFG_PATH, (const uint8_t *)buf,
                                                (uint32_t)strlen(buf));
                printf("[menu] added the archive rows to %s (%s)\n", CFG_PATH,
                       (e ? rbfs_strerror(e) : "ok"));
            }
        }
        // 2026-11-20: トラッカーの項目（@tracker）が無い古い設定にも行を足す。窓は 18 行までなので、末尾ではなく
        // 「mp3,ogg,wav,sgt : 再生」の行の前へ差し込む（末尾だと .sgt の 18 行目で、行が 1 つ多い設定では切れて出なかった）
        if (((!strstr(buf, "@tracker")) &&
             (!strstr(buf, "# 2026-11-20 トラッカー")))) {
            static const char __in_flash("fmenu") ADD2[] =
                "# 2026-11-20 トラッカー（足した。要らなければ行の頭に # を付ける）\n"
                "mid,smf,sgt : トラッカーで開く = @tracker\n";
            const size_t have = strlen(buf), add = ((sizeof ADD2 - 1u));
            if ((((have + add) + 2u) < CFG_MAX)) {
                char *at = strstr(buf, "\nmp3,ogg,wav,sgt :");
                at = ((at ? (at + 1) : (buf + have))); // 無ければ末尾へ
                if ((((at == (buf + have)) && have) &&
                     (buf[(have - 1)] != '\n'))) {
                    buf[have] = '\n';
                    buf[(have + 1)] = 0;
                    at++;
                }
                memmove((at + add), at, (strlen(at) + 1u));
                memcpy(at, ADD2, add);
                const rbfs_err_t e = rbfs_write(CFG_PATH, (const uint8_t *)buf,
                                                (uint32_t)strlen(buf));
                printf("[menu] added the tracker row to %s (%s)\n", CFG_PATH,
                       (e ? rbfs_strerror(e) : "ok"));
            }
        }
        // 2026-12-01: フォントのインストール（@fontinstall）の行が無い古い設定にも足す。
        // 「* : 開く」の行の前へ（拡張子ごとの行が先に当たるように）
        if (((!strstr(buf, "@fontinstall")) &&
             (!strstr(buf, "# 2026-12-01 フォント")))) {
            static const char __in_flash("fmenu") ADDF[] =
                "# 2026-12-01 フォントのインストール（足した。要らなければ行の頭に # を付ける）\n"
                "ttf,otf,ttc : フォントをインストール = @fontinstall\n";
            const size_t have = strlen(buf), add = ((sizeof ADDF - 1u));
            if ((((have + add) + 2u) < CFG_MAX)) {
                char *at = strstr(buf, "\n* : 開く");
                at = ((at ? (at + 1) : (buf + have))); // 無ければ末尾へ
                if ((((at == (buf + have)) && have) &&
                     (buf[(have - 1)] != '\n'))) {
                    buf[have] = '\n';
                    buf[(have + 1)] = 0;
                    at++;
                }
                memmove((at + add), at, (strlen(at) + 1u));
                memcpy(at, ADDF, add);
                const rbfs_err_t e = rbfs_write(CFG_PATH, (const uint8_t *)buf,
                                                (uint32_t)strlen(buf));
                printf("[menu] added the font install row to %s (%s)\n",
                       CFG_PATH, (e ? rbfs_strerror(e) : "ok"));
            }
        }
        // 2026-11-22: C64 の SID の曲（sidplay.sgx、SPEC_sidplay.md §9）の行が無い古い設定にも足す。トラッカーと同じく
        // 「mp3,ogg,wav,sgt : 再生」の行の前へ
        if (((!strstr(buf, "sidplay.sgx")) &&
             (!strstr(buf, "# 2026-11-22 SID")))) {
            static const char __in_flash("fmenu") ADD3[] =
                "# 2026-11-22 SID（足した。要らなければ行の頭に # を付ける）\n"
                "sid : 再生 = S:/bin/sidplay.sgx %f\n"
                "sid : 曲を選んで再生 = ? S:/bin/sidplay.sgx -s 1 %f\n"
                "sid : WAV に書き出す (96kHz/24bit) = ! S:/bin/sidplay.sgx -wav %f\n"
                "sid : MP3 に変換 (320kbps) = ! S:/bin/sidplay.sgx -mp3 %f\n"
                "sid : 中身を見る = S:/bin/sidplay.sgx -info %f\n";
            const size_t have = strlen(buf), add = ((sizeof ADD3 - 1u));
            if ((((have + add) + 2u) < CFG_MAX)) {
                char *at = strstr(buf, "\nmp3,ogg,wav,sgt :");
                at = ((at ? (at + 1) : (buf + have)));
                if ((((at == (buf + have)) && have) &&
                     (buf[(have - 1)] != '\n'))) {
                    buf[have] = '\n';
                    buf[(have + 1)] = 0;
                    at++;
                }
                memmove((at + add), at, (strlen(at) + 1u));
                memcpy(at, ADD3, add);
                const rbfs_err_t e = rbfs_write(CFG_PATH, (const uint8_t *)buf,
                                                (uint32_t)strlen(buf));
                printf("[menu] added the SID rows to %s (%s)\n", CFG_PATH,
                       (e ? rbfs_strerror(e) : "ok"));
            }
        }
        for (const char *s = buf; (*s);) {
            const char *e = strchr(s, '\n');
            if ((!e))
                e = ((s + strlen(s)));
            parse_line(s, e);
            s = (((*e) ? (e + 1) : e));
        }
        pmem_free(buf);
    }
    rbfs_finish();
    if (fb)
        vga_set_fb_visible(true);
    printf("[menu] %u context menu rows from %s\n", nrows, CFG_PATH);
}

unsigned fmenu_match(const char *ext, bool is_dir, uint8_t *idx, unsigned max) {
    if ((!rows))
        return 0;
    char k[16];
    unsigned kn = 0;
    k[(kn++)] = ',';
    for (unsigned i = 0; ((ext && ext[i]) && ((kn + 2u) < sizeof k)); (i++))
        k[(kn++)] = low(ext[i]);
    k[(kn++)] = ',';
    k[kn] = 0;
    const bool has_ext = ((kn > 2u));
    unsigned n = 0;
    for (unsigned i = 0; ((i < nrows) && (n < max)); (i++)) {
        const row_t *r = (&rows[i]);
        const bool hit =
            ((is_dir ? (strstr(r->exts, ",/,") != NULL)
                     : ((strstr(r->exts, ",*,") != NULL) ||
                        (has_ext && (strstr(r->exts, k) != NULL)))));
        if ((!hit))
            continue;
        bool dup = false;
        for (unsigned j = 0; ((j < n) && (!dup)); (j++))
            dup = (!strcmp(rows[idx[j]].action, r->action));
        if ((!dup))
            idx[(n++)] = (uint8_t)i;
    }
    return n;
}
const char *fmenu_label(unsigned i) {
    return (((rows && (i < nrows)) ? rows[i].label : ""));
}
const char *fmenu_action(unsigned i) {
    return (((rows && (i < nrows)) ? rows[i].action : ""));
}
