// 開始後の長い仕事の振り分け（filer_work、毎フレーム）。2026-11-28 に fio.c から分けた（SPEC_dynload.md）: fio.c・fpng.c・fload.c は
// 動的ロードの区画 filer で、ここから走らせる仕事（rb_work = Ruby・SGX などのプログラム、ZMODEM など）は終わるまで戻らない。
// 振り分けが区画の中にあると、プログラムの間ずっと区画の関数がスタックに残り、区画を下ろせない（下ろすと戻り先が消える）。
#include "filer/fstr.h"
#include "filer/ime.h"
#include "filer/settings.h"
#include "filer/fwallpaper.h"
#include "filer/fassoc.h"
#include "filer/fmenu.h"
#include "filer/fdrvfix.h"
#include "app/rtcsave.h"
#include "filer/fstartup.h"
#include "filer/fshot.h"
#include "filer/filer.h"
#include "filer/filer_int.h"
#include "filer/fview.h"
#include "input/sgremote.h"
#if SGNANO_RUBY
#include "ruby/rbrun.h"
#include "filer/fzm.h"
#endif

void filer_work(void) {
    fio_work();  // 一覧を読み終えていたら並べ替える（数百項目で 1ms 弱）
    fpng_work(); // PNG の解読（中で app_yield を回す）
#if SGNANO_RUBY
    if (rb_want_run)
        rb_work(); // Ruby（2026-10-11）: 走らせる（終わるまで戻らない。中で app_yield）
#endif
#if SGNANO_RUBY
    if (fzm_want)
        fzm_work(); // ZMODEM（2026-10-16）: 頼まれていれば走らせる（同じく終わるまで戻らない）
    if (fshot_want)
        fshot_work(); // FB を PNG で保存（2026-10-18）: 書く（終わるまで戻らない）
#endif
    if (sgremote_want)
        sgremote_work();
    if (fstr_want())
        fstr_work(); // 表示の言語を読み込む（2026-10-25、フラッシュ。読む間は FB を隠す）
    if (settings_want())
        settings_work(); // 表示の言語・IME・キーボードロケール・壁紙をまとめて読む・書く（2026-11-03）
    if (fwp_want())
        fwp_work(); // 壁紙の読み込み・描画（起動直後・FB 再取得時・設定変更時。2026-11-24）
    if (fmenu_want())
        fmenu_work(); // コンテキストメニューの設定（2026-11-14）
    filer_font_install_work(); // フォントのインストール（S: の読みはアプリタスクで）2026-12-01
    if (fdrvfix_want())
        fdrvfix_work(); // ドライブ文字の固定（2026-11-16）
    if (rtcsave_want_create())
        rtcsave_create_work(); // 時刻を残すファイルを S: に作る（2026-11-16）
    if (fassoc_want())
        fassoc_work(); // 拡張子と起動するプログラムの対応表（2026-11-06）
    if (fstartup_want())
        fstartup_work(); // ブート自動起動の設定（2026-11-07）
    (void)
        ime_work(); // ファイラータスクが頼んだ IME の作成（アプリタスクで。2026-11-03）
}
