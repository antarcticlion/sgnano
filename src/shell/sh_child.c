// シェル sgsh から子の言語を走らせる（2026-11-02、PLAN_shell_lang.md の段 2〜4）。
// 子の出力は rbterm の sink でここへ来る。言語のタスク（core1）が書くので、シェルのタスクは
// 環から取り出して端末・パイプ・リダイレクトへ流すだけにする。入力は逆に、子が「1 行ください」と
// 待ち、シェルのタスクが端末・パイプから 1 行読んで渡す。
#include "sh_int.h"
#include "ruby/rbterm.h"
#include "ruby/rbchild.h"
#include "python/pyrun.h"
#include "sgx/sgx.h"
#include "sgx/comrun_image.h"
#include "rtos/m33beatos.h" // mb_sleep_us（子の stop_req でシェルを止めない眠り）
int sgbasic_builtin_main(const void *api, int argc,
                         char **argv); // src/basic/fw/sgb_fw.c
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

#define CH_OUT_CAP 32768u
#define CH_ERR_CAP 8192u
#define CH_OUT_CAP_SMALL 4096u
#define CH_ERR_CAP_SMALL 1024u
#define CH_IN_CAP 2048u

// パイプ（2026-11-03）。PSRAM のシェルのヒープに固定の 8KB を何本か持ち、段のあいだで流す。
// 書き手は満杯なら眠り、読み手は空なら眠る。最後の段が終わったら reader_gone / eof で解く。
#define PIPE_MAX 4u
#define PIPE_BYTES 8192u
typedef struct {
    uint8_t *buf;
    volatile uint32_t head, tail;
    volatile bool eof, reader_gone, used;
} sh_pipe_t;
static sh_pipe_t pipes[PIPE_MAX];

// シェルの入口で呼ぶ。パイプの受け場はシェルのヒープ（PSRAM）にあり、ヒープはシェルを始めるたびに新しくなるので、前の回の番地を捨てる
void sh_pipe_reset(void) {
    memset(
        pipes, 0,
        sizeof pipes); // ヒープはシェルのたびに新しいので、番地を持ち越さない
}

// 空いているパイプを 1 本取る。受け場（8KB）は最初に使うときに取り、そのあとは持ち続ける（作り直すと断片化するため）
static sh_pipe_t *pipe_new(void) {
    for (unsigned i = 0; (i < PIPE_MAX); (i++)) {
        sh_pipe_t *p = (&pipes[i]);
        if (p->used)
            continue;
        if ((!p->buf))
            p->buf = sh_alloc(PIPE_BYTES);
        if ((!p->buf))
            return NULL;
        p->head = ((p->tail = 0));
        p->eof = ((p->reader_gone = false));
        p->used = true;
        return p;
    }
    return NULL;
}
// パイプを返す。読み手も書き手も、まだ待っていれば起きて抜けるように eof・reader_gone も立てる
static void pipe_release(sh_pipe_t *p) {
    if ((!p))
        return;
    p->reader_gone = true;
    p->eof = true;
    p->used = false;
}
// 書き手（前の段のタスク）: 満杯なら 1ms ずつ眠って待つ。読み手が居なくなった・止める頼みが来たら、残りは捨てて戻る
static void pipe_put(sh_pipe_t *p, const char *s, unsigned n,
                     const volatile bool *stop) {
    for (unsigned i = 0; (i < n); (i++)) {
        while (((p->head - p->tail) >= PIPE_BYTES)) {
            if ((p->reader_gone || (stop && (*stop))))
                return;
            SA->sleep_us(1000);
        }
        p->buf[(p->head & (PIPE_BYTES - 1u))] = (uint8_t)s[i];
        __sync_synchronize();
        p->head = ((p->head + 1u));
    }
}
// 読み手（次の段のタスク）: 空なら眠って待つ。書き手が終わって空なら 0（終わり）、止める頼みなら -1
static int pipe_get(sh_pipe_t *p, char *dst, unsigned max,
                    const volatile bool *stop) {
    while ((p->tail == p->head)) {
        if (p->eof)
            return 0;
        if ((stop && (*stop)))
            return -1;
        SA->sleep_us(1000);
    }
    unsigned n = 0;
    while (((n < max) && (p->tail != p->head))) {
        dst[(n++)] = (char)p->buf[(p->tail & (PIPE_BYTES - 1u))];
        __sync_synchronize();
        p->tail = ((p->tail + 1u));
    }
    return (int)n;
}

typedef struct {
    uint8_t *out, *err;
    uint32_t out_cap, err_cap;
    volatile uint32_t oh, ot, eh, et;
    char in[CH_IN_CAP];
    volatile uint16_t in_len, in_pos;
    volatile bool in_want, in_eof, stop;
    io_t *io;
    sh_pipe_t *in_pipe, *out_pipe; // パイプの段（2026-11-03）
} child_io_t;

// 環へ書く（子のタスク）。いっぱいならシェルが取り出すまで眠る。
static void ring_put(uint8_t *buf, uint32_t cap, volatile uint32_t *head,
                     const volatile uint32_t *tail, const char *s, unsigned n,
                     const child_io_t *c) {
    for (unsigned i = 0; (i < n); (i++)) {
        while ((((*head) - (*tail)) >= cap)) {
            if (c->stop)
                return;
            SA->sleep_us(1000);
        }
        buf[((*head) & (cap - 1u))] = (uint8_t)s[i];
        __sync_synchronize();
        *head = (((*head) + 1u));
    }
}
static uint32_t ring_get(const uint8_t *buf, uint32_t cap,
                         const volatile uint32_t *head, volatile uint32_t *tail,
                         char *dst, uint32_t max) {
    uint32_t n = 0;
    while (((n < max) && ((*tail) != (*head)))) {
        dst[(n++)] = (char)buf[((*tail) & (cap - 1u))];
        __sync_synchronize();
        *tail = (((*tail) + 1u));
    }
    return n;
}

// rbterm の sink（子のタスクから呼ばれる）
static void child_out(const char *s, unsigned n, bool is_err, void *user) {
    child_io_t *c = user;
    if (((!is_err) && c->out_pipe)) {
        pipe_put(c->out_pipe, s, n, (&c->stop));
        return;
    }
    if (is_err)
        ring_put(c->err, c->err_cap, (&c->eh), (&c->et), s, n, c);
    else
        ring_put(c->out, c->out_cap, (&c->oh), (&c->ot), s, n, c);
}
// rbterm の sink の入力口（子のタスクから呼ばれる）。パイプの段ならパイプから、そうでなければ in_want を立てて、
// シェルのタスクが fill_input で 1 行入れてくれるのを待つ（子のタスクからは端末に触らない）
static int child_in(unsigned char *buf, unsigned max, void *user) {
    child_io_t *c = user;
    if ((!max))
        return 0;
    if (c->in_pipe) {
        const int n = pipe_get(c->in_pipe, (char *)buf, max, (&c->stop));
        return (((n < 0) ? 0 : n));
    }
    for (;;) {
        if (c->stop)
            return 0;
        if ((c->in_pos < c->in_len)) {
            unsigned n = ((c->in_len - c->in_pos));
            if ((n > max))
                n = max;
            memcpy(buf, (c->in + c->in_pos), n);
            c->in_pos = (uint16_t)(c->in_pos + n);
            return (int)n;
        }
        if (c->in_eof)
            return 0;
        c->in_want = true;
        __sync_synchronize();
        while ((c->in_want && (!c->stop)))
            SA->sleep_us(1000);
    }
}

// 子の stdout / stderr の環を、シェルの行き先（端末・パイプ・リダイレクト）へ流す。**シェルのタスクからだけ呼ぶ**（環の読み手を 1 つにする）
static void drain_one(child_io_t *c, bool err) {
    char tmp[256];
    for (;;) {
        const uint32_t n = ((err ? ring_get(c->err, c->err_cap, (&c->eh),
                                            (&c->et), tmp, sizeof tmp)
                                 : ring_get(c->out, c->out_cap, (&c->oh),
                                            (&c->ot), tmp, sizeof tmp)));
        if ((!n))
            break;
        if (err)
            io_ewrite(c->io, tmp, n);
        else
            io_write(c->io, tmp, n);
    }
}

// パイプの前の段の stderr（2026-11-06）。前の段は自分のタスクで走るが、その環を読むのはシェルのタスクだけにする
// （読み手を 1 つに。段のタスクから端末へ書かない）。pipe_run_all が段ごとに登録し、前景の待ちの輪が一緒に流す
static child_io_t *stage_err[PIPE_MAX];
static void stage_err_add(child_io_t *c) {
    for (unsigned i = 0; (i < PIPE_MAX); (i++))
        if ((!stage_err[i])) {
            stage_err[i] = c;
            return;
        }
}
static void stage_err_drain(void) {
    for (unsigned i = 0; (i < PIPE_MAX); (i++))
        if (stage_err[i])
            drain_one(stage_err[i], true);
}
static void stage_err_remove(const child_io_t *c) {
    for (unsigned i = 0; (i < PIPE_MAX); (i++))
        if ((stage_err[i] == c))
            stage_err[i] = NULL;
}
// 前景（シェルのタスク）で流す: この子の stdout・stderr と、パイプの前の段の stderr
static void drain_fg(child_io_t *c) {
    drain_one(c, false);
    drain_one(c, true);
    stage_err_drain();
}

// 子が 1 行待っている: シェルの入り口（端末・パイプ・<）から 1 行読んで渡す
static void fill_input(child_io_t *c) {
    if ((!c->in_want))
        return;
    io_t *io = c->io;
    if (io->in) { // パイプ・ファイル: バイトのまま、受け場いっぱいに渡す
        // 1 行ずつ渡すと、行ごとに子との待ち合わせ（1ms 以上）が入り、短い行の
        // 3MB が 8 分たっても終わらなかった（2026-12-19）。流すパイプ（pipe_get）も
        // 行では切らないので、受け手は行の途中で切れることを前提にしている
        uint32_t n = 0;
        while (((n < CH_IN_CAP) &&
                ((io->in_pos < io->in_n) || sh_in_more(io)))) {
            const uint32_t have = ((io->in_n - io->in_pos));
            const uint32_t room = ((CH_IN_CAP - n));
            const uint32_t k = (((have < room) ? have : room));
            memcpy((c->in + n), (io->in + io->in_pos), k);
            io->in_pos += k;
            n += k;
        }
        c->in_len = (uint16_t)n;
        c->in_pos = 0;
        if ((!n))
            c->in_eof = true;
        __sync_synchronize();
        c->in_want = false;
        return;
    }
    sbuf_t line = {0};
    const bool got = io_getline(io, (&line));
    if ((!got))
        c->in_eof = true;
    else {
        uint32_t n = line.n;
        if ((n > (CH_IN_CAP - 2u)))
            n = ((CH_IN_CAP - 2u));
        memcpy(c->in, sb_str((&line)), n);
        c->in[(n++)] = '\n';
        c->in_len = (uint16_t)n;
        c->in_pos = 0;
    }
    sb_free((&line));
    __sync_synchronize();
    c->in_want = false;
}

// 名前の終わりが ext か（大文字小文字を区別しない。FAT の名前が大文字のことがあるため）
static bool ext_is(const char *path, const char *ext) {
    const size_t n = strlen(path), m = strlen(ext);
    if ((n < m))
        return false;
    for (size_t i = 0; (i < m); (i++)) {
        char a = path[((n - m) + i)], b = ext[i];
        if (((a >= 'A') && (a <= 'Z')))
            a = (char)((a - 'A') + 'a');
        if (((b >= 'A') && (b <= 'Z')))
            b = (char)((b - 'A') + 'a');
        if ((a != b))
            return false;
    }
    return true;
}

// 子 1 つぶんの入出力（stdout 32KB・stderr 8KB の環と、1 行の入力）をシェルのヒープから 1 塊で取る。
// SRAM 単体などシェルヒープが小さい環境では 4KB + 1KB へ自動フォールバックする。
static child_io_t *child_io_new(io_t *io) {
    uint32_t oc = CH_OUT_CAP, ec = CH_ERR_CAP;
    child_io_t *c = sh_alloc(((sizeof *c + oc) + ec));
    if ((!c)) {
        oc = CH_OUT_CAP_SMALL;
        ec = CH_ERR_CAP_SMALL;
        c = sh_alloc(((sizeof *c + oc) + ec));
    }
    if ((!c))
        return NULL;
    memset(c, 0, sizeof *c);
    c->io = io;
    c->out_cap = oc;
    c->err_cap = ec;
    c->out = (uint8_t *)(c + 1);
    c->err = ((c->out + oc));
    return c;
}

// 子が終わるまで、出力を流し、入力を渡し、Ctrl-C を見る（bg はシェルの後ろ: 出力はシェルが流す）
// 前景の子が終わった: sink を外し、子が変えた画面モード・テキスト面の表示を戻して、子が再確保した FB を解放し、シェルの端末を描き直す
static void child_return_to_shell(void) {
    rbterm_set_sink(NULL, NULL, NULL);
    if ((SA->mode() != SGX_MODE_TEXT))
        (void)SA->set_mode(SGX_MODE_TEXT);
    if (SA->set_fb_visible)
        SA->set_fb_visible(false);
    if (SA->fb_release)
        (void)SA->fb_release();
    SA->set_text_visible(true);
    term_force_redraw();
}

// 前景（シェルが待つ 1 本）は全体の sink、背景・パイプの段はタスクごとの sink を使う（2026-11-03）。
// 【2026-11-06】背景・パイプの段の行き先は *sk に入れて子を始める口へ渡し、子のタスクが始めに自分に結ぶ
// （以前は予約を先着順で取らせていて、言語の違う段が並ぶと行き先が入れ替わり得た）。前景は NULL を返す
static const rbterm_sink_t *sink_begin(child_io_t *c, bool bg, rbterm_in_fn in,
                                       rbterm_sink_t *sk) {
    if (bg) {
        sk->out = child_out;
        sk->in = in;
        sk->user = c;
        return sk;
    }
    rbterm_set_sink(child_out, in, c);
    return NULL;
}
// 子を始められなかったときに、sink_begin で付けた全体の行き先を外す（背景は子が結ぶ前なので何もしない）
static void sink_failed(bool bg) {
    if ((!bg))
        rbterm_set_sink(NULL, NULL, NULL);
}

// 子を始められなかったときの知らせ。前景は stderr へ、背景は環へ入れてシェルのタスクに流させる
// （背景のタスクから端末へ書かない。io_eprintf は term_out とキーの見張りを触る）
static void child_err(child_io_t *c, bool bg, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void child_err(child_io_t *c, bool bg, const char *fmt, ...) {
    char t[200];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    if ((n <= 0))
        return;
    const unsigned len =
        (unsigned)((n < (int)sizeof t) ? n : ((int)sizeof t - 1));
    if (bg)
        ring_put(c->err, c->err_cap, (&c->eh), (&c->et), t, len, c);
    else
        io_ewrite(c->io, t, len);
}

// ハンドル付きの言語子を待つ（複数インスタンス対応。2026-11-24）
// 【2026-12-05、監査 M2-4】背景・パイプの段も、止める頼みから 2 秒で答えなければ強く止める
// （以前は背景では印を下ろすだけで、止まらない子が残った）。前景は今までどおり（Shift+ESC は別の道）
static void child_wait_id(child_io_t *c, int id, bool (*active)(int),
                          void (*stop)(int), void (*force)(int), bool bg) {
    uint32_t stop_ms = 0;
    while (active(id)) {
        if (((!bg) && sh_system_mode)) {
            (void)mb_sleep_us(2000);
            continue;
        }
        if ((!bg)) {
            drain_fg(c);
            if (c->in_want)
                fill_input(c);
            if (sh_intr()) {
                c->stop = true;
                stop(id);
            }
        } else if (c->stop) {
            c->stop = false;
            stop(id);
            if ((!stop_ms))
                stop_ms = ((SA->ms() | 1u));
        }
        if (((bg && stop_ms) && ((SA->ms() - stop_ms) > 2000u))) {
            force(id);
            stop_ms = 0;
        }
        (void)mb_sleep_us(2000);
    }
    if ((!bg))
        drain_fg(c);
}

// MicroPython を子として走らせ、終わるまで待つ（bg = 背景・パイプの段では自分のタスクで待ち、端末には触らない）
static int run_python(const sh_lang_opts_t *o, child_io_t *c, bool bg) {
    const char *why = NULL;
    py_child_opts_t po = {
        .path = o->path,
        .size = o->size,
        .text = o->text,
        .text_len = o->text_len,
        .name = o->name,
        .cwd = o->cwd,
        .argv = o->argv,
        .argc = o->argc,
        .repl = o->repl,
        .compile_only = o->compile_only,
        .repl_after = o->repl_after,
    };
    // 端末からの入力は PY.keys（py_key）から読む。sink の入力口を渡すと、REPL が
    // シェルの行編集（R.keys）で待って、PY.keys のキーが届かなくなる（2026-11-02）。
    // パイプ・リダイレクトのときだけ sink の入力口を使う（io->in がある）
    rbterm_sink_t sk;
    po.sink =
        sink_begin(c, bg, ((c->io->in || c->in_pipe) ? child_in : NULL), (&sk));
    const int py_id = py_open_child_ex((&po), (&why));
    if ((py_id < 0)) {
        sink_failed(bg);
        child_err(c, bg, "%s: %s\n",
                  ((o->name && (*o->name)) ? o->name : "python"),
                  (why ? why : "could not start Python"));
        return 1;
    }
    child_wait_id(c, py_id, py_child_active, py_child_stop, py_child_force_stop,
                  bg);
    const int code = py_child_code(py_id);
    py_child_release(py_id);
    if ((!bg))
        child_return_to_shell();
    return code;
}

// mruby を子として走らせ、終わるまで待つ。mrbc（コンパイルだけ）の結果は、前景ならここ（シェルのタスク）で書き出す
static int run_ruby(const sh_lang_opts_t *o, child_io_t *c, bool bg) {
    const char *why = NULL;
    rb_child_opts_t ro = {
        .path = o->path,
        .size = o->size,
        .text = o->text,
        .text_len = o->text_len,
        .name = o->name,
        .cwd = o->cwd,
        .out_path = o->out_path,
        .argv = o->argv,
        .argc = o->argc,
        .repl = o->repl,
        .check_only = o->check_only,
        .compile_only = o->compile_only,
    };
    rbterm_sink_t sk;
    ro.sink = sink_begin(c, bg, child_in, (&sk));
    const int rb_id = rb_child_open_ex((&ro), (&why));
    if ((rb_id < 0)) {
        sink_failed(bg);
        child_err(c, bg, "%s: %s\n",
                  ((o->name && (*o->name)) ? o->name : "ruby"),
                  (why ? why : "could not start Ruby"));
        return 1;
    }
    child_wait_id(c, rb_id, rb_child_active, rb_child_stop, rb_child_force_stop,
                  bg);
    int code = rb_child_code(rb_id);
    const char *opath = NULL;
    uint8_t *obuf = NULL;
    uint32_t olen = 0;
    if (((!bg) &&
         rb_child_take_output(rb_id, (&opath), (&obuf),
                              (&olen)))) { // mrbc: シェルのタスクで書き出す
        const int e =
            ((olen ? sh_write_file(opath, (const char *)obuf, olen) : 0));
        if (e) {
            child_err(c, bg, "mrbc: %s: %s\n", opath, sh_strerror(e));
            code = 1;
        } else
            io_printf(c->io, "wrote %s (%lu bytes)\n", opath,
                      (unsigned long)olen);
        rb_child_output_done(rb_id);
    }
    rb_child_release(rb_id);
    if ((!bg))
        child_return_to_shell();
    return code;
}

// SGX の session のプログラム（SG BASIC・SGX）が終わるまで待つ。Ctrl-C（背景は
// c->stop）で止める頼み、2 秒で強制的に止める。drain なら前景の出力を流し入力を
// 渡す
static void wait_prog(int id, child_io_t *c, bool bg, bool drain) {
    uint32_t stop_ms = 0;
    while (sgx_prog_alive(id)) {
        if (drain)
            drain_fg(c);
        if (((!bg) && c->in_want))
            fill_input(c);
        const bool asked = ((bg ? c->stop : sh_intr()));
        if (asked) {
            c->stop = (!bg);
            sgx_prog_stop(id);
            if ((!stop_ms))
                stop_ms = ((SA->ms() | 1u));
        }
        if ((stop_ms && ((SA->ms() - stop_ms) > 2000u))) {
            sgx_prog_force_stop(id); // 子のタスクだけを止める
            stop_ms = 0;
        }
        // SA->sleep_us は止める頼みでシェルまで戻ってしまう
        (void)mb_sleep_us(2000);
    }
    // 背景・パイプの段の環はシェルのタスクだけが読む（sh_bg_poll・drain_fg。
    // 読み手を 1 つに）
    if ((!bg))
        drain_fg(c);
}

// 終わったプログラムの終了コードを取って返す。SIGKILL で止めた（128 + 9）なら 1
static int prog_finish(int id) {
    int code = sgx_prog_code(id);
    if ((code > 128))
        code = 1;
    sgx_prog_release(id);
    return code;
}

// SG BASIC を、シェルと同じ SGX の session の子のプログラムとして走らせる。
// Ctrl-C で止める頼み、2 秒で強制的に止める
static int run_basic(const sh_lang_opts_t *o, child_io_t *c, bool bg) {
    const char *path = ((o->path ? o->path : "SGBASIC"));
    char dir[SH_PATH];
    if (o->path)
        sh_dirname(o->path, dir, sizeof dir);
    else
        snprintf(dir, sizeof dir, "%s", sh_cwd());
    rbterm_sink_t sk;
    const rbterm_sink_t *sp = sink_begin(c, bg, child_in, (&sk));
    const int id =
        sgx_spawn_builtin(sgbasic_builtin_main, "SG BASIC", (256u * 1024u), 0,
                          path, dir, o->basic_argc, o->basic_argv, sp);
    if ((id < 0)) {
        sink_failed(bg);
        child_err(c, bg, "sgbasic: could not start (%d)\n", id);
        return 1;
    }
    wait_prog(id, c, bg, (!bg));
    const int code = prog_finish(id);
    if ((!bg))
        child_return_to_shell();
    return code;
}

#define SGX_CAP_BYTES                                                          \
    (64u * 1024u) // 前景の SGX の端末の出力の控え（あふれたら後ろを残す）
static void flush_sgx_capture(const char *cap, unsigned n, bool over);

// 前景の SGX は画面を持つ。rbterm の sink を付けると rbterm_draw が止まり、
// 子の text_puts がテキスト面へ出ない（2026-11-04）。シェルの端末は描かない。
// 【2026-11-16】子が端末に書いた字を控え、終わったらシェルの端末に流し直す
// （シェルの画面とバックログに残す。以前は終わったときシェルが自分の写しで
// 描き直し、子の出力が消えた）。子の出力はシェルのカーソルの位置から。
// 控えの置き場を返す（取れなければ NULL で、控えない）
static char *sgx_capture_start(void) {
    sh_child_owns_screen = true;
    rbterm_set_sink(NULL, NULL, NULL);
    char *cap = sh_alloc(SGX_CAP_BYTES);
    if (cap)
        rbterm_capture_begin(cap, SGX_CAP_BYTES);
    unsigned r = 0, col = 0;
    term_cursor_pos((&r), (&col));
    rbterm_locate(col, r);
    return cap;
}

// comrun へ渡す引数（パスと後ろの引数）。sh_free で返す。COM でなければ NULL
static const char **com_args(const sh_lang_opts_t *o, int *argc) {
    *argc = 0;
    if ((o->lang != SH_LANG_COM))
        return NULL;
    const unsigned max = (((o->argv && (o->argc > 0)) ? (unsigned)o->argc : 0u));
    const char **v = sh_alloc(((max + 2u) * sizeof *v));
    if ((!v))
        return NULL;
    if (o->path)
        v[((*argc)++)] = o->path;
    for (unsigned i = 0; (i < max); (i++))
        if (o->argv[i])
            v[((*argc)++)] = o->argv[i];
    return v;
}

// SGX のプログラム（ファイルか、ファームに埋め込んだ像）を子として走らせる。
// 前景の SGX は画面を持つので sink は付けない
static int run_sgx(const sh_lang_opts_t *o, child_io_t *c, bool bg) {
    // シェルから走らせた SGX の相対パスは、シェルのいまのフォルダから
    // （2026-11-02、more などのコマンド）。プログラム自身の場所は
    // program_path() で分かる
    const char *dir = ((o->cwd ? o->cwd : "S:"));
    rbterm_sink_t sk;
    const rbterm_sink_t *sp = NULL;
    char *cap = NULL;
    const bool has_in = ((c->io->in != NULL) || (c->in_pipe != NULL));
    const bool to_tty = (((!bg) && io_out_tty(c->io)) && (!c->out_pipe));
    if (to_tty) {
        cap = sgx_capture_start();
        if (has_in)
            rbterm_set_sink(NULL, child_in, c);
    } else {
        sp = sink_begin(c, bg, (has_in ? child_in : NULL), (&sk));
    }
    int com_argc = 0;
    const char **com_av = com_args(o, (&com_argc));
    const int id =
        ((o->lang == SH_LANG_COM)
             ? (com_av ? sgx_spawn_image(comrun_image, comrun_image_size,
                                         "comrun", dir, com_argc, com_av, sp)
                       : -1)
             : (o->image ? sgx_spawn_image(o->image, o->image_n, o->name, dir,
                                           o->argc, o->argv, sp)
                         : sgx_spawn_program(o->path, dir, o->argc, o->argv,
                                             sp)));
    sh_free(com_av);
    if ((id < 0)) {
        if (to_tty) {
            rbterm_set_sink(NULL, NULL, NULL);
            sh_child_owns_screen = false;
            (void)rbterm_capture_end(NULL);
            if (cap)
                sh_free(cap);
        } else {
            sink_failed(bg);
        }
        child_err(
            c, bg, "%s: could not start (%s)\n", (o->name ? o->name : "sgx"),
            ((id == -SGX_ENOMEM) ? "not enough PSRAM" : sh_strerror((-id))));
        return 1;
    }
    // 背景の SGX の出力は sh_bg_poll（シェルのタスク）が流す。ここで読むと環の
    // 読み手が 2 つになり、端末（term_out）とキー（sh_intr）を背景のタスクから
    // 触ってしまう（2026-11-06 の精査で直した）
    wait_prog(id, c, bg, ((!bg) && (!to_tty)));
    const int code = prog_finish(id);
    if (to_tty) {
        rbterm_set_sink(NULL, NULL, NULL);
        bool over = false;
        const unsigned n = rbterm_capture_end((&over));
        // 【2026-11-16】下ろし忘れていた（2026-11-04 から）: 子が終わったあと
        // シェルが定期の描き直しをせず、プロンプトが次のキーまで画面に
        // 出なかった
        sh_child_owns_screen = false;
        child_return_to_shell();
        // 控えた出力をシェルの端末へ（バックログにも残る）。子の改行は LF だけ
        // なので、前が CR でない LF を CR LF にして流す
        flush_sgx_capture(cap, n, over);
        sh_free(cap);
    } else if ((!bg)) {
        rbterm_set_sink(NULL, NULL, NULL);
        child_return_to_shell();
    }
    return code;
}

// 言語ごとの走らせ方へ振り分ける（Ruby は既定）
static int run_lang(const sh_lang_opts_t *o, child_io_t *c, bool bg) {
    switch (o->lang) {
    case SH_LANG_PYTHON:
        return run_python(o, c, bg);
    case SH_LANG_BASIC:
        return run_basic(o, c, bg);
    case SH_LANG_SGX:
    case SH_LANG_COM:
        return run_sgx(o, c, bg);
    default:
        return run_ruby(o, c, bg);
    }
}

// 拡張子から言語を決める。走らせられる拡張子でなければ false
static bool lang_of_ext(const char *path, int *lang) {
    static const struct {
        const char *ext;
        int lang;
    } E[] = {{".py", SH_LANG_PYTHON}, {".rb", SH_LANG_RUBY},
             {".mrb", SH_LANG_RUBY},  {".bas", SH_LANG_BASIC},
             {".sgb", SH_LANG_BASIC}, {".sgx", SH_LANG_SGX},
             {".com", SH_LANG_COM},   {".68k", SH_LANG_COM},
             {".x", SH_LANG_COM}};
    for (unsigned k = 0; (k < (sizeof E / sizeof E[0])); (k++))
        if (ext_is(path, E[k].ext)) {
            *lang = E[k].lang;
            return true;
        }
    return false;
}

// ---- 統一ジョブ管理（前方宣言、本体はファイル末尾）----
sh_launch_mode_t sh_next_launch_mode = SH_LAUNCH_FG;
static int job_start_lang(const sh_lang_opts_t *o, const char *label,
                          sh_launch_mode_t mode, io_t *io);

// ジョブの一覧・Done に出す名前（ファイルか名前）。
// 【2026-12-05】ファイルの無い実行（-e・-c）は名前が「-e」「-c」だけなので、
// 言語のコマンド名を前に付ける（「[2] -c &」と出ていた。ユーザー報告）
static const char *lang_label(const sh_lang_opts_t *o, char *lab, size_t n) {
    const bool has_path = ((o->path && (*o->path)));
    if (((!has_path) && (o->name && (o->name[0] == '-')))) {
        static const char *const cmd[] = {"mruby", "micropython", "sgbasic",
                                          "sgx", "comrun"};
        const unsigned li = (unsigned)o->lang;
        snprintf(lab, n, "%s %s",
                 ((li < (sizeof cmd / sizeof cmd[0])) ? cmd[li] : "run"),
                 o->name);
        return lab;
    }
    if (has_path)
        return o->path;
    return (((o->name && (*o->name)) ? o->name : "job"));
}

static int lang_run_sync(const sh_lang_opts_t *o, const char *label,
                         io_t *io);

// 言語のコマンド（mruby・micropython・sgbasic・sgcalc など）の共通の入口。
// sh_next_launch_mode（start / detach / & で設定）を消費し、
// 対話端末なら統一ジョブ管理（Ctrl-Z・fg・bg・suspend・resume 対応）で走らせる
int sh_lang_run(const sh_lang_opts_t *o, io_t *io) {
    const sh_launch_mode_t mode = sh_next_launch_mode;
    sh_next_launch_mode = SH_LAUNCH_FG;
    if (sh_system_mode) { // mruby の Kernel#system の中では言語を入れ子にしない
        io_eprintf(
            io, "%s: a language program cannot be started from Kernel#system\n",
            ((o->name && (*o->name)) ? o->name : "run"));
        return 1;
    }
    char lab[80];
    const char *label = lang_label(o, lab, sizeof lab);
    // バックグラウンド・サスペンド起動、または対話端末のフォアグラウンド起動は
    // 統一ジョブ管理へ
    if (((mode != SH_LAUNCH_FG) || (io_out_tty(io) && (!io->in)))) {
        return job_start_lang(o, label, mode, io);
    }
    return lang_run_sync(o, label, io);
}

// リダイレクト・パイプ中の同期フォアグラウンド実行
static int lang_run_sync(const sh_lang_opts_t *o, const char *label,
                         io_t *io) {
    child_io_t *c = child_io_new(io);
    if ((!c)) {
        io_eprintf(io, "%s: out of memory\n", label);
        return 1;
    }
    // 子の stop_req（Ctrl-C・Shift+ESC）でシェルまで終わらせない
    sh_child_busy = true;
    // キーは子のもの（Ctrl-C / Shift+ESC だけ止める頼みにする）
    rb_shell_child_busy(true);
    const int code = run_lang(o, c, false);
    rb_shell_child_busy(false);
    // 子の間に打ったキーを、シェルの次のコマンドとして解釈しない（2026-11-02）
    SA->key_clear();
    // 念のため、子の間に残ったシェルの stop_req を戻す
    rb_child_reset_stop();
    sh_child_busy = false;
    sh_free(c);
    return code;
}

// 拡張子から言語を決め、ファイルを確かめる。だめなら知らせて false
static bool run_file_check(const char *abs, int *lang, sgx_stat_t *st,
                           io_t *io) {
    if ((!lang_of_ext(abs, lang))) {
        io_eprintf(io,
                   "run: %s: only .rb / .mrb / .py / .bas / .sgb / .sgx / "
                   ".com / .68k / .x are supported yet\n",
                   abs);
        return false;
    }
    if ((!sh_stat(abs, st))) {
        io_eprintf(io, "run: %s: %s\n", abs, "no such file");
        return false;
    }
    if (st->is_dir) {
        io_eprintf(io, "run: %s: is a directory\n", abs);
        return false;
    }
    // .sgx は置き場へ直に読む（2026-11-06、ABI 4.0）ので丸ごと読む言語の 1MB の
    // 上限は無い（像の上限はローダーが SGX_LOAD_MAX で見る）
    if ((((*lang) != SH_LANG_SGX) && ((*lang) != SH_LANG_COM) &&
         (st->size > (1024u * 1024u)))) {
        io_eprintf(io, "run: %s: the file is too large (1 MB at most)\n", abs);
        return false;
    }
    return true;
}

// ファイル名で走らせる
// （`x.rb`・`run x.py`・`start /b x.sgx`・`detach x.sgx` など）
int sh_job_start_file(const char *abs, int argc, char **argv,
                      sh_launch_mode_t mode, io_t *io) {
    if (sh_system_mode) {
        io_eprintf(
            io,
            "run: a language program cannot be started from Kernel#system\n");
        return 1;
    }
    int lang;
    sgx_stat_t st;
    if ((!run_file_check(abs, (&lang), (&st), io)))
        return 1;
    const bool rb = ((lang == SH_LANG_RUBY));
    const bool sx = ((lang == SH_LANG_SGX));
    const bool com = ((lang == SH_LANG_COM));

    char name[64];
    sh_basename(abs, name, sizeof name);
    const char *av[1] = {abs};
    const char *const *pargv = (const char *const *)argv;
    int pargc = argc;
    if (((rb || sx || com) && (pargc > 0))) {
        pargv++;
        pargc--;
    } // Ruby の ARGV・SGX/comrun の argv はファイル名を含まない
    sh_lang_opts_t o = {
        .lang = (sh_lang_t)lang,
        .path = abs,
        .size = st.size,
        .name = name,
        .cwd = sh_cwd(),
        .argv = pargv,
        .argc = pargc,
        .basic_argv = (const char *const *)av,
        .basic_argc = 1,
    };
    sh_next_launch_mode = mode;
    return sh_lang_run((&o), io);
}

int sh_child_run(const char *abs, int argc, char **argv, io_t *io) {
    const sh_launch_mode_t mode = sh_next_launch_mode;
    sh_next_launch_mode = SH_LAUNCH_FG;
    return sh_job_start_file(abs, argc, argv, mode, io);
}

// comrun 組み込みコマンドから、拡張子を問わず comrun に渡して走らせる（2026-12-15）。
// `.com` / `.68k` / `.x` 以外の sgcc フラット (.bin) や OS-9 の拡張子なしモジュールも comrun で走らせる。
int sh_child_run_comrun(const char *abs, int argc, char **argv, io_t *io) {
    const sh_launch_mode_t mode = sh_next_launch_mode;
    sh_next_launch_mode = SH_LAUNCH_FG;
    if (sh_system_mode) {
        io_eprintf(io, "comrun: a program cannot be started from Kernel#system\n");
        return 1;
    }
    sgx_stat_t st;
    if ((!sh_stat(abs, (&st)))) {
        io_eprintf(io, "comrun: %s: no such file\n", abs);
        return 1;
    }
    if (st.is_dir) {
        io_eprintf(io, "comrun: %s: is a directory\n", abs);
        return 1;
    }
    char name[64];
    sh_basename(abs, name, sizeof name);
    const char *const *pargv = (const char *const *)argv;
    int pargc = argc;
    if (pargc > 0) { // argv[0] はファイル名（comrun の argv にはパスと後ろの引数だけを渡す）
        pargv++;
        pargc--;
    }
    sh_lang_opts_t o = {
        .lang = SH_LANG_COM,
        .path = abs,
        .size = st.size,
        .name = name,
        .cwd = sh_cwd(),
        .argv = pargv,
        .argc = pargc,
    };
    sh_next_launch_mode = mode;
    return sh_lang_run((&o), io);
}

// ---- パイプの段（2026-11-03）----
// 前の段をタスクで走らせ、その出力を次の段の入力へ流す。
// 最後の段はシェルのタスクで走らせる。
typedef struct {
    sh_lang_opts_t o;
    child_io_t *c;
    io_t tty; // 前の段の出力・エラーは端子へ（最後の段はシェルの io）
    char name[64];
    const char *path;
    char **argv;
    int argc;
    const char *basic_argv[2];
    sh_pipe_t *in_pipe, *out_pipe;
    volatile bool done;
    volatile int code;
} pipe_stage_t;

// パイプの前の段のタスク。走り終えたら、次の段へ eof を、
// 前の段へ「読み手が居なくなった」を伝える
static void pipe_stage_main(void *arg) {
    pipe_stage_t *st = arg;
    const int code = run_lang((&st->o), st->c, true);
    if (st->out_pipe)
        st->out_pipe->eof = true; // 次の段へ終わりを伝える
    if (st->in_pipe)
        st->in_pipe->reader_gone = true; // 前の段を止める
    st->code = code;
    __sync_synchronize();
    st->done = true;
    SA->task_exit();
}

// パイプの 1 段のコマンドから、言語と argv を決める（言語のプログラムだけ。
// 組み込みのコマンドの段は sh_main.c が扱う）
static bool pipe_stage_opts(const sh_pipe_cmd_t *cmd, pipe_stage_t *st) {
    if ((((!cmd->path) || (!cmd->argv)) || (cmd->argc <= 0)))
        return false;
    sgx_stat_t stat;
    if ((((!sh_stat(cmd->path, (&stat))) || stat.is_dir) ||
         (stat.size > (1024u * 1024u))))
        return false;
    int lang;
    if ((!lang_of_ext(cmd->path, (&lang))))
        return false;
    const bool py = ((lang == SH_LANG_PYTHON));
    const bool ba = ((lang == SH_LANG_BASIC));
    sh_basename(cmd->path, st->name, sizeof st->name);
    st->path = cmd->path;
    st->argv = cmd->argv;
    st->argc = cmd->argc;
    st->basic_argv[0] = cmd->path;
    st->basic_argv[1] = NULL;
    st->o = (sh_lang_opts_t){
        .lang = (sh_lang_t)lang,
        .path = cmd->path,
        .size = stat.size,
        .text = cmd->text,
        .text_len = cmd->text_len,
        .name = st->name,
        .cwd = sh_cwd(),
        .argv = (((py || ba) ? (const char *const *)cmd->argv
                             : (const char *const *)(cmd->argv + 1))),
        .argc = ((py ? cmd->argc : (ba ? 0 : (cmd->argc - 1)))),
        .basic_argv = (const char *const *)st->basic_argv,
        .basic_argc = ((ba ? 1 : 0)),
    };
    return true;
}

// 終わった段の記憶を返す
// （まだ走っている段は返さない。呼び手が done を見てから呼ぶ）
static void pipe_stage_free(pipe_stage_t *st) {
    if ((!st))
        return;
    if (st->c)
        sh_free(st->c);
    sh_free(st);
}

// パイプの前の段と、そのつなぎの環
typedef struct {
    pipe_stage_t *stages[PIPE_MAX];
    sh_pipe_t *plist[PIPE_MAX];
    int ns, np;
} pipe_run_t;

// 前の段を 1 つ準備してタスクで走らせる。prev は前のつなぎ（最初は NULL）。
// 新しいつなぎを返す。だめなら知らせて NULL
static sh_pipe_t *pipe_start_stage(pipe_run_t *R, const sh_pipe_cmd_t *cmd,
                                   sh_pipe_t *prev, io_t *io) {
    pipe_stage_t *st = sh_alloc(sizeof *st);
    if ((!st)) {
        io_eprintf(io, "pipe: out of memory\n");
        return NULL;
    }
    memset(st, 0, sizeof *st);
    if ((!pipe_stage_opts(cmd, st))) {
        io_eprintf(io, "pipe: %s: cannot run\n", cmd->path);
        pipe_stage_free(st);
        return NULL;
    }
    sh_pipe_t *p = pipe_new();
    if ((!p)) {
        io_eprintf(io, "pipe: no free pipe\n");
        pipe_stage_free(st);
        return NULL;
    }
    R->plist[(R->np++)] = p;
    st->tty = (io_t){0}; // 前の段のエラーは端子へ
    st->c = child_io_new((&st->tty));
    if ((!st->c)) {
        io_eprintf(io, "pipe: out of memory\n");
        pipe_stage_free(st);
        return NULL;
    }
    st->c->in_pipe = prev;
    st->c->out_pipe = p;
    stage_err_add(st->c); // この段の stderr は前景の待ちの輪が流す
    // 最初の段は端末から読まない（背景と同じ）
    st->c->in_eof = ((prev == NULL));
    st->in_pipe = prev;
    st->out_pipe = p;
    // 優先度は背景の言語のサブタスク（M33BEATOS の 22）と同じ prio 1（= 22）。
    // 【2026-12-13】以前は 3（= 26）で、背景で空回りするプログラム（start /b の
    // ループなど）があると段のタスクが一度も走れず、パイプが戻らなかった。
    // 同じ優先度ならタイムスライスで順番に走る
    if ((!SA->task_create(pipe_stage_main, st, (16u * 1024u), 1, false,
                          "sh pipe"))) {
        io_eprintf(io, "pipe: could not start a stage\n");
        stage_err_remove(st->c);
        pipe_stage_free(st);
        return NULL;
    }
    // 【2026-11-06】以前はここで 20ms 待って、段のタスクが予約の行き先を
    // 取るのを待っていた。いまは行き先を子を始める口で渡すので待たない
    R->stages[(R->ns++)] = st;
    return p;
}

// 最後の段をシェルのタスクで前景として走らせる。準備できなければ知らせて 1
static int pipe_run_last(const sh_pipe_cmd_t *cmd, sh_pipe_t *prev,
                         pipe_stage_t *last, io_t *io) {
    if ((!pipe_stage_opts(cmd, last))) {
        io_eprintf(io, "pipe: %s: cannot run\n", cmd->path);
        return 1;
    }
    last->tty = (*io); // 最後の段の出力・エラーはシェルの行き先へ
    last->c = child_io_new((&last->tty));
    if ((!last->c)) {
        io_eprintf(io, "pipe: out of memory\n");
        return 1;
    }
    last->c->in_pipe = prev;
    last->c->in_eof = ((prev == NULL));
    sh_child_busy = true;
    rb_shell_child_busy(true);
    const int code = run_lang((&last->o), last->c, false);
    rb_shell_child_busy(false);
    SA->key_clear();
    rb_child_reset_stop();
    sh_child_busy = false;
    return code;
}

// 前の段すべてに止める頼みを出す
static void pipe_stop_stages(const pipe_run_t *R) {
    for (int i = 0; (i < R->ns); (i++)) {
        if (R->stages[i]->out_pipe)
            R->stages[i]->out_pipe->reader_gone = true;
        if (R->stages[i]->c)
            R->stages[i]->c->stop = true;
    }
}

// 前の段が終わるのを ms まで待つ。intr なら待つ間の Ctrl-C で止め直す
static void pipe_wait_stages(const pipe_run_t *R, uint32_t ms, bool intr) {
    const uint32_t t0 = SA->ms();
    for (int i = 0; (i < R->ns); (i++)) {
        while (((!R->stages[i]->done) && ((SA->ms() - t0) < ms))) {
            if ((intr && sh_intr()))
                R->stages[i]->c->stop = true;
            // SA->sleep_us は止める頼みでシェルまで戻ってしまう（監査 M2-4）
            (void)mb_sleep_us(2000);
        }
    }
}

// まだ走っている段を止めて片づける。全部の段が終わって受け場を返せたら true
static bool pipe_cleanup(pipe_run_t *R) {
    pipe_stop_stages(R);
    pipe_wait_stages(R, 2000u, false);
    bool all_done = true;
    stage_err_drain(); // 前の段が最後に書いた stderr を流してから外す
    for (int i = 0; (i < R->ns); (i++)) {
        if (R->stages[i]->c)
            stage_err_remove(R->stages[i]->c);
        // まだ走っている段の記憶は解放しない（セッションの終わりに片づく）
        if (R->stages[i]->done)
            pipe_stage_free(R->stages[i]);
        else
            all_done = false;
    }
    if (all_done) {
        for (int i = 0; (i < R->np); (i++))
            pipe_release(R->plist[i]);
    }
    return all_done;
}

// 言語のプログラムをパイプでつないで走らせる。前の段はそれぞれのタスク、
// 最後の段はシェルのタスクで前景として走らせ、最後の段が終わったら前の段を
// 止める。finished = 全部の段が終わって受け場を返せた
static int pipe_run_all(const sh_pipe_cmd_t *cmds, int n, io_t *io,
                        bool *finished) {
    pipe_run_t R;
    memset((&R), 0, sizeof R);
    pipe_stage_t last;
    memset((&last), 0, sizeof last);
    sh_pipe_t *prev = NULL;
    bool ok = true;
    for (int i = 0; ((i < (n - 1)) && ok); (i++)) {
        prev = pipe_start_stage((&R), (&cmds[i]), prev, io);
        ok = ((prev != NULL));
    }
    int code = 1;
    if (ok) {
        code = pipe_run_last((&cmds[(n - 1)]), prev, (&last), io);
        if (last.c) {
            // 最後の段が終わった: 前の段を止め、終わるのを待つ
            pipe_stop_stages((&R));
            pipe_wait_stages((&R), 5000u, true);
        }
    }
    const bool all_done = pipe_cleanup((&R));
    if (last.c)
        sh_free(last.c);
    if (finished)
        *finished = all_done;
    return code;
}

// パイプの入口（sh_main.c から）。段の数は PIPE_MAX + 1 まで
int sh_child_pipeline_run(const sh_pipe_cmd_t *cmds, int n, io_t *io,
                          bool *finished) {
    if (finished)
        *finished = false;
    if ((((!cmds) || (n < 2)) || (n > ((int)PIPE_MAX + 1))))
        return 1;
    if (sh_system_mode) {
        io_eprintf(
            io,
            "pipe: a language program cannot be started from Kernel#system\n");
        return 1;
    }
    return pipe_run_all(cmds, n, io, finished);
}

// ---- 統一ジョブ管理（2026-11-24）----
// フォアグラウンド・バックグラウンド・サスペンド起動（start / detach / &）および
// fg / bg / suspend / resume / stop / ends / wait / jobs / Ctrl-Z を単一のジョブ表で扱う。
// 待機用のラッパータスクを作らず、シェルタスクが各ジョブの生存・出力流し・回収を直接行う。
#define SH_JOBS_MAX 8

typedef enum {
    JOB_FREE = 0,
    JOB_SLEEP,
    JOB_SGX,
    JOB_BASIC,
    JOB_RUBY,
    JOB_PYTHON,
} sh_job_kind_t;

typedef enum {
    JOB_RUN = 0,
    JOB_SUSPENDED,
} sh_job_state_t;

typedef struct {
    sh_job_kind_t kind;
    sh_job_state_t state;
    int id;
    char *text;
    // sleep 用
    uint32_t end_ms;
    uint32_t rem_ms;
    // SGX / BASIC / Ruby / Python 用インスタンス識別子
    int prog_id;
    int inst_id;
    // 前景直描画 SGX 用（Ctrl-Z でサスペンドしたとき画面モードを退避・復元する）
    bool owns_screen;
    bool holds_fb;
    int saved_mode;
    char *cap;
    bool py_repl_sink; // 前景の Python の REPL（出力を rbterm の sink で受ける。fg で付け直す。監査 M2-3）
    // 入出力（タスク単位 sink 経由のジョブ用）
    child_io_t *c;
    io_t tty;
    // 停止管理
    bool stopping;
    uint32_t stop_ms;
    int code;
} sh_job_t;

static sh_job_t sh_jobs[SH_JOBS_MAX];
static int sh_next_job_id = 1;

void sh_jobs_reset(void) {
    memset(sh_jobs, 0, sizeof sh_jobs);
    sh_next_job_id = 1;
    sh_next_launch_mode = SH_LAUNCH_FG;
}

static const char *job_kind_name(sh_job_kind_t k) {
    switch (k) {
    case JOB_SLEEP:
        return "Sleep";
    case JOB_SGX:
        return "SGX";
    case JOB_BASIC:
        return "BASIC";
    case JOB_RUBY:
        return "Ruby";
    case JOB_PYTHON:
        return "Python";
    default:
        return "?";
    }
}

static int job_alloc_slot(void) {
    for (int i = 0; (i < SH_JOBS_MAX); (i++))
        if ((sh_jobs[i].kind == JOB_FREE))
            return i;
    return -1;
}

static bool job_is_alive(const sh_job_t *j) {
    switch (j->kind) {
    case JOB_SLEEP:
        if (j->stopping)
            return false;
        if ((j->state == JOB_SUSPENDED))
            return true;
        return (((int32_t)(SA->ms() - j->end_ms) < 0));
    case JOB_SGX:
    case JOB_BASIC:
        return sgx_prog_alive(j->prog_id);
    case JOB_RUBY:
        return rb_child_active(j->inst_id);
    case JOB_PYTHON:
        return py_child_active(j->inst_id);
    default:
        return false;
    }
}

bool sh_jobs_hold_fb(void) {
    for (int i = 0; (i < SH_JOBS_MAX); (i++)) {
        if (((sh_jobs[i].kind != JOB_FREE) && sh_jobs[i].holds_fb))
            return true;
    }
    return false;
}

static bool job_suspend_impl(sh_job_t *j) {
    if (((j->kind == JOB_FREE) || (j->state == JOB_SUSPENDED)))
        return false;
    bool ok = false;
    switch (j->kind) {
    case JOB_SLEEP: {
        const int32_t rem = (int32_t)(j->end_ms - SA->ms());
        j->rem_ms = (((rem > 0) ? (uint32_t)rem : 0u));
        ok = true;
        break;
    }
    case JOB_SGX:
    case JOB_BASIC:
        ok = sgx_prog_suspend(j->prog_id);
        break;
    case JOB_RUBY:
        ok = rb_child_suspend(j->inst_id);
        break;
    case JOB_PYTHON:
        ok = py_child_suspend(j->inst_id);
        break;
    default:
        break;
    }
    if (ok)
        j->state = JOB_SUSPENDED;
    return ok;
}

static bool job_resume_impl(sh_job_t *j) {
    if (((j->kind == JOB_FREE) || (j->state != JOB_SUSPENDED)))
        return false;
    bool ok = false;
    switch (j->kind) {
    case JOB_SLEEP:
        j->end_ms = ((SA->ms() + j->rem_ms));
        ok = true;
        break;
    case JOB_SGX:
    case JOB_BASIC:
        ok = sgx_prog_resume(j->prog_id);
        break;
    case JOB_RUBY:
        ok = rb_child_resume(j->inst_id);
        break;
    case JOB_PYTHON:
        ok = py_child_resume(j->inst_id);
        break;
    default:
        break;
    }
    if (ok)
        j->state = JOB_RUN;
    return ok;
}

static void job_stop_impl(sh_job_t *j, bool force) {
    if ((j->kind == JOB_FREE))
        return;
    j->stopping = true;
    if ((!j->stop_ms))
        j->stop_ms = ((SA->ms() | 1u));
    if (j->c)
        j->c->stop = true;
    switch (j->kind) {
    case JOB_SLEEP:
        j->state = JOB_RUN;
        j->rem_ms = 0;
        j->end_ms = SA->ms();
        j->code = 130;
        break;
    case JOB_SGX:
    case JOB_BASIC:
        j->state = JOB_RUN;
        if (force)
            sgx_prog_force_stop(j->prog_id);
        else
            sgx_prog_stop(j->prog_id);
        break;
    case JOB_RUBY:
        j->state = JOB_RUN;
        if (force)
            rb_child_force_stop(j->inst_id);
        else
            rb_child_stop(j->inst_id);
        break;
    case JOB_PYTHON:
        j->state = JOB_RUN;
        if (force)
            py_child_force_stop(j->inst_id);
        else
            py_child_stop(j->inst_id);
        break;
    default:
        break;
    }
}

static void flush_sgx_capture(const char *cap, unsigned n, bool over) {
    if ((!cap))
        return;
    if (over)
        term_outs("...\r\n");
    unsigned from = 0;
    for (unsigned i = 0; (i < n); (i++)) {
        if (((cap[i] == '\n') && ((i == 0) || (cap[(i - 1)] != '\r')))) {
            if ((i > from))
                term_out((cap + from), (i - from));
            term_outs("\r\n");
            from = ((i + 1u));
        }
    }
    if ((n > from))
        term_out((cap + from), (n - from));
}

static void shell_restore_screen(bool release_fb) {
    rbterm_set_sink(NULL, NULL, NULL);
    if ((SA->mode() != SGX_MODE_TEXT))
        (void)SA->set_mode(SGX_MODE_TEXT);
    if (SA->set_fb_visible)
        SA->set_fb_visible(false);
    if (((release_fb && (!sh_jobs_hold_fb())) && SA->fb_release))
        (void)SA->fb_release();
    SA->set_text_visible(true);
    term_force_redraw();
}

// mrbc の書き出し: Ruby のサブタスクがコンパイルした中身をファイルへ
static int reap_ruby_output(int inst, int code, io_t *io) {
    const char *opath = NULL;
    uint8_t *obuf = NULL;
    uint32_t olen = 0;
    if ((!rb_child_take_output(inst, (&opath), (&obuf), (&olen))))
        return code;
    io_t tty = {0};
    io_t *out = ((io ? io : (&tty)));
    const int e = ((olen ? sh_write_file(opath, (const char *)obuf, olen) : 0));
    if (e) {
        io_eprintf(out, "mrbc: %s: %s\n", opath, sh_strerror(e));
        code = 1;
    } else
        io_printf(out, "wrote %s (%lu bytes)\n", opath, (unsigned long)olen);
    rb_child_output_done(inst);
    return code;
}

// 種類ごとに終了コードを回収してサブタスクを返す
static int reap_code(const sh_job_t *j, io_t *io) {
    int code = j->code;
    switch (j->kind) {
    case JOB_SGX:
    case JOB_BASIC:
        code = sgx_prog_code(j->prog_id);
        if ((code > 128))
            code = 1;
        sgx_prog_release(j->prog_id);
        break;
    case JOB_RUBY:
        code = reap_ruby_output(j->inst_id, rb_child_code(j->inst_id), io);
        rb_child_release(j->inst_id);
        rb_child_reset_stop();
        break;
    case JOB_PYTHON:
        code = py_child_code(j->inst_id);
        py_child_release(j->inst_id);
        break;
    case JOB_SLEEP:
    default:
        break;
    }
    return code;
}

// 終了したジョブの後片づけと終了コード回収
static int job_reap(sh_job_t *j, bool announce, io_t *io) {
    if ((j->kind == JOB_FREE))
        return 0;
    if (j->c) {
        drain_one(j->c, false);
        drain_one(j->c, true);
    }
    const int code = reap_code(j, io);
    const int id = j->id;
    char *text = j->text;
    const bool had_fb = j->holds_fb;
    if (j->cap)
        sh_free(j->cap);
    if (j->c)
        sh_free(j->c);
    memset(j, 0, sizeof *j);
    if ((((had_fb && (!sh_jobs_hold_fb())) && (SA->mode() == SGX_MODE_TEXT)) &&
         SA->fb_release))
        (void)SA->fb_release();
    if (announce) {
        io_t tty = {0};
        io_t *out = ((io ? io : (&tty)));
        if (code)
            io_printf(out, "[%d] Exit %d %s\n", id, code, (text ? text : ""));
        else
            io_printf(out, "[%d] Done %s\n", id, (text ? text : ""));
    }
    sh_free(text);
    return code;
}

// 言語のサブタスクのキー・出力の前景の印（id < 0 で下ろす）
static void fg_mark(int kind, int id) {
    if ((kind == JOB_PYTHON))
        py_child_set_fg(id);
    else if ((kind == JOB_RUBY))
        rb_child_set_fg(id);
}

// その画面モードは FB を使うか
static bool mode_holds_fb(int mode) {
    return ((((mode == SGX_MODE_TEXT_FB) || (mode == SGX_MODE_TEXT_LR_C8)) ||
             (mode == SGX_MODE_TEXT_LR_C4)));
}

// 控えた画面モードと FB の表示を戻す
static void fg_restore_mode(const sh_job_t *j) {
    if ((j->saved_mode && (j->saved_mode != SA->mode())))
        (void)SA->set_mode(j->saved_mode);
    if ((j->holds_fb && SA->set_fb_visible))
        SA->set_fb_visible(true);
}

// 前景に出す: 前景の印と、Ctrl-Z で控えた画面を戻す
static void fg_enter(sh_job_t *j, bool is_sleep) {
    if ((!is_sleep)) {
        sh_child_busy = true;
        rb_shell_child_busy(true);
        fg_mark((int)j->kind, j->inst_id);
    }
    sh_clear_intr();
    sh_clear_susp();
    // 【2026-12-05、監査 M2-3】Ctrl-Z で控えた画面モード・FB は、画面を直に持つ
    // SGX だけでなく Python・Ruby・BASIC でも戻す（以前は owns_screen の
    // 中だけで、fg のあと画面がシェルのままだった）
    if (((!is_sleep) && (!j->owns_screen))) {
        fg_restore_mode(j);
        // 止めたとき shell_restore_screen が外した REPL の出力先を付け直す
        if (j->py_repl_sink)
            rbterm_set_sink(child_out, NULL, j->c);
    }
    if (j->owns_screen) {
        sh_child_owns_screen = true;
        fg_restore_mode(j);
        if ((!j->cap)) {
            j->cap = sh_alloc(SGX_CAP_BYTES);
            if (j->cap)
                rbterm_capture_begin(j->cap, SGX_CAP_BYTES);
            unsigned r = 0, col = 0;
            term_cursor_pos((&r), (&col));
            rbterm_locate(col, r);
        }
    }
}

// 前景の印を下ろしてシェルへ戻す（止めたとき・終わったとき）
static void fg_leave(int kind) {
    fg_mark(kind, -1);
    rb_shell_child_busy(false);
    SA->key_clear();
}

// Ctrl-Z: 画面を控えてシェルへ戻す（job_suspend_impl が通ったあと）
static void fg_suspended(sh_job_t *j, bool is_sleep) {
    if (j->c) {
        j->c->in_eof = true;
        j->c->io = (&j->tty);
    }
    if (j->owns_screen) {
        j->saved_mode = SA->mode();
        j->holds_fb = mode_holds_fb(j->saved_mode);
        bool over = false;
        const unsigned n = ((j->cap ? rbterm_capture_end((&over)) : 0u));
        sh_child_owns_screen = false;
        // サスペンド中は FB を解放しない（fg 時に描画内容を保持）
        shell_restore_screen(false);
        if ((j->cap && n))
            flush_sgx_capture(j->cap, n, over);
        if (j->cap) {
            sh_free(j->cap);
            j->cap = NULL;
        }
    } else if ((!is_sleep)) {
        j->saved_mode = SA->mode();
        j->holds_fb = mode_holds_fb(j->saved_mode);
        shell_restore_screen(false);
    }
    if ((!is_sleep)) {
        fg_leave((int)j->kind);
        sh_child_busy = false;
    }
}

// 終わったジョブを片づけてシェルの画面へ戻す
static int fg_finish(sh_job_t *j, bool is_sleep, io_t *io) {
    char *cap = NULL;
    unsigned cap_n = 0;
    bool cap_over = false;
    if (j->owns_screen) {
        if (j->cap) {
            cap_n = rbterm_capture_end((&cap_over));
            cap = j->cap;
            j->cap = NULL;
        }
        sh_child_owns_screen = false;
    }
    // 【2026-12-04、監査 H2-2】job_reap は j を 0 で消すので、種類は先に控える
    // （後で読んでいて前景の印が下りず、同じ枠を使う背景の仕事にキーを
    // 取られた）
    const int kind = (int)j->kind;
    const int code = job_reap(j, false, io);
    if ((!is_sleep)) {
        fg_leave(kind);
        rb_child_reset_stop();
        sh_child_busy = false;
        shell_restore_screen(true);
        if (cap) {
            flush_sgx_capture(cap, cap_n, cap_over);
            sh_free(cap);
        }
    }
    return code;
}

// Ctrl-Z が押されていればサスペンドする。止めたら true
static bool fg_try_suspend(sh_job_t *j, bool is_sleep, io_t *io) {
    if ((!sh_susp()))
        return false;
    sh_clear_susp();
    if ((!job_suspend_impl(j)))
        return false;
    fg_suspended(j, is_sleep);
    io_printf(io, "\n[%d] Suspended %s\n", j->id, (j->text ? j->text : ""));
    return true;
}

// 待つ輪の 1 周: 出力を流し、Ctrl-C・Ctrl-Z を見る。Ctrl-Z で止めたら true
static bool fg_step(sh_job_t *j, bool is_sleep, io_t *io) {
    if ((j->c && (!j->owns_screen))) {
        drain_fg(j->c);
        if (j->c->in_want)
            fill_input(j->c);
    }
    // Ctrl-C: 停止要求（2 秒応答しなければ SIGKILL）
    if (sh_intr()) {
        sh_clear_intr();
        job_stop_impl(j, false);
    }
    // Ctrl-Z: サスペンドしてバックグラウンドジョブ一覧へ残し、
    // 即座にプロンプトへ戻る
    if (fg_try_suspend(j, is_sleep, io))
        return true;
    if (((j->stopping && j->stop_ms) && ((SA->ms() - j->stop_ms) > 2000u))) {
        job_stop_impl(j, true);
        j->stop_ms = 0;
    }
    return false;
}

// ジョブをフォアグラウンドで待つ（通常起動・start /f・fg の共通ループ）
static int job_wait_fg(sh_job_t *j, io_t *io) {
    if ((j->state == JOB_SUSPENDED))
        (void)job_resume_impl(j);
    if (j->c) {
        j->c->io = io;
        j->c->in_eof = false;
    }
    const bool is_sleep = ((j->kind == JOB_SLEEP));
    fg_enter(j, is_sleep);
    while (job_is_alive(j)) {
        if (((!is_sleep) && sh_system_mode)) {
            (void)mb_sleep_us(2000);
            continue;
        }
        if (fg_step(j, is_sleep, io))
            return 0;
        (void)mb_sleep_us(2000);
    }
    return fg_finish(j, is_sleep, io);
}

// 前景の SGX が画面を直に持つ: 端末の出力先を外し、出力を控え始める
static void sgx_fg_take_screen(sh_job_t *j) {
    j->owns_screen = true;
    j->saved_mode = SGX_MODE_TEXT;
    j->cap = sgx_capture_start();
}

// SGX のサブタスクを起こす。だめなら理由を返す（起きたら NULL）
static const char *start_sgx(sh_job_t *j, const sh_lang_opts_t *o,
                             sh_launch_mode_t mode,
                             const rbterm_sink_t *sk) {
    j->kind = JOB_SGX;
    const bool fg_direct = ((mode == SH_LAUNCH_FG));
    const char *dir = ((o->cwd ? o->cwd : "S:"));
    if (fg_direct)
        sgx_fg_take_screen(j);
    const rbterm_sink_t *sp = ((fg_direct ? NULL : sk));
    int com_argc = 0;
    const char **com_av = com_args(o, (&com_argc));
    const int id =
        ((o->lang == SH_LANG_COM)
             ? (com_av ? sgx_spawn_image(comrun_image, comrun_image_size,
                                         "comrun", dir, com_argc, com_av, sp)
                       : -1)
             : (o->image ? sgx_spawn_image(o->image, o->image_n, o->name, dir,
                                           o->argc, o->argv, sp)
                         : sgx_spawn_program(o->path, dir, o->argc, o->argv,
                                             sp)));
    sh_free(com_av);
    if ((id >= 0)) {
        j->prog_id = id;
        return NULL;
    }
    if (fg_direct) {
        sh_child_owns_screen = false;
        (void)rbterm_capture_end(NULL);
        if (j->cap) {
            sh_free(j->cap);
            j->cap = NULL;
        }
    }
    return (((id == -SGX_ENOMEM) ? "not enough PSRAM" : sh_strerror((-id))));
}

// SG BASIC のサブタスクを起こす。だめなら理由を返す
static const char *start_basic(sh_job_t *j, const sh_lang_opts_t *o,
                               const rbterm_sink_t *sk) {
    j->kind = JOB_BASIC;
    const char *path = ((o->path ? o->path : "SGBASIC"));
    char dir[SH_PATH];
    if (o->path)
        sh_dirname(o->path, dir, sizeof dir);
    else
        snprintf(dir, sizeof dir, "%s", sh_cwd());
    const int id =
        sgx_spawn_builtin(sgbasic_builtin_main, "SG BASIC", (128u * 1024u), 0,
                          path, dir, o->basic_argc, o->basic_argv, sk);
    if ((id < 0))
        return "could not start SG BASIC";
    j->prog_id = id;
    return NULL;
}

// Ruby のサブタスクを起こす。だめなら理由を返す
static const char *start_ruby(sh_job_t *j, const sh_lang_opts_t *o,
                              const rbterm_sink_t *sk) {
    j->kind = JOB_RUBY;
    rb_child_opts_t ro = {
        .path = o->path,
        .size = o->size,
        .text = o->text,
        .text_len = o->text_len,
        .name = o->name,
        .cwd = o->cwd,
        .out_path = o->out_path,
        .argv = o->argv,
        .argc = o->argc,
        .repl = o->repl,
        .check_only = o->check_only,
        .compile_only = o->compile_only,
        .sink = sk,
    };
    const char *why = NULL;
    const int rb_id = rb_child_open_ex((&ro), (&why));
    if ((rb_id < 0))
        return ((why ? why : "could not start Ruby"));
    j->inst_id = rb_id;
    return NULL;
}

// MicroPython のサブタスクを起こす。前景の REPL は端末へ直に出す。
// だめなら理由を返す
static const char *start_python(sh_job_t *j, const sh_lang_opts_t *o,
                                sh_launch_mode_t mode,
                                const rbterm_sink_t *sk) {
    j->kind = JOB_PYTHON;
    const bool fg_repl = (((mode == SH_LAUNCH_FG) && o->repl));
    py_child_opts_t po = {
        .path = o->path,
        .size = o->size,
        .text = o->text,
        .text_len = o->text_len,
        .name = o->name,
        .cwd = o->cwd,
        .argv = o->argv,
        .argc = o->argc,
        .repl = o->repl,
        .compile_only = o->compile_only,
        .repl_after = o->repl_after,
        .sink = ((fg_repl ? NULL : sk)),
    };
    if (fg_repl) {
        rbterm_set_sink(child_out, NULL, j->c);
        j->py_repl_sink = true;
    }
    const char *why = NULL;
    const int py_id = py_open_child_ex((&po), (&why));
    if ((py_id >= 0)) {
        j->inst_id = py_id;
        return NULL;
    }
    if (fg_repl)
        rbterm_set_sink(NULL, NULL, NULL);
    return ((why ? why : "could not start Python"));
}

// ジョブの枠を取って中身を初める。だめなら知らせて NULL
static sh_job_t *job_new_lang(const char *label, sh_launch_mode_t mode,
                              io_t *io) {
    const int slot = job_alloc_slot();
    if ((slot < 0)) {
        io_eprintf(io, "sgsh: too many jobs (max %d)\n", SH_JOBS_MAX);
        return NULL;
    }
    sh_job_t *j = (&sh_jobs[slot]);
    memset(j, 0, sizeof *j);
    j->tty = (io_t){0};
    j->c = child_io_new((&j->tty));
    j->text = sh_strdup(label);
    if (((!j->c) || (!j->text))) {
        if (j->c)
            sh_free(j->c);
        sh_free(j->text);
        memset(j, 0, sizeof *j);
        io_eprintf(io, "sgsh: out of memory\n");
        return NULL;
    }
    j->c->in_eof = ((mode != SH_LAUNCH_FG));
    j->id = (sh_next_job_id++);
    j->state = JOB_RUN;
    return j;
}

static int job_start_lang(const sh_lang_opts_t *o, const char *label,
                          sh_launch_mode_t mode, io_t *io) {
    sh_job_t *j = job_new_lang(label, mode, io);
    if ((!j))
        return 1;
    rbterm_sink_t sk = {.out = child_out, .in = child_in, .user = j->c};
    const char *why;
    if (((o->lang == SH_LANG_SGX) || (o->lang == SH_LANG_COM)))
        why = start_sgx(j, o, mode, (&sk));
    else if ((o->lang == SH_LANG_BASIC))
        why = start_basic(j, o, (&sk));
    else if ((o->lang == SH_LANG_RUBY))
        why = start_ruby(j, o, (&sk));
    else
        why = start_python(j, o, mode, (&sk));
    if (why) {
        io_eprintf(io, "%s: %s\n", label, why);
        sh_free(j->c);
        sh_free(j->text);
        memset(j, 0, sizeof *j);
        return 1;
    }
    if ((mode == SH_LAUNCH_SUSP)) {
        (void)job_suspend_impl(j);
        io_printf(io, "[%d] Suspended %s\n", j->id, j->text);
        return 0;
    }
    if ((mode == SH_LAUNCH_BG)) {
        io_printf(io, "[%d] %s &\n", j->id, j->text);
        return 0;
    }
    return job_wait_fg(j, io);
}

int sh_job_start_sleep(long ms, const char *text, sh_launch_mode_t mode,
                       io_t *io) {
    if ((ms < 0))
        ms = 0;
    // 時刻の差は 32 ビットの符号つきで比べるので、
    // 24 日（2^31 ms）未満に収める（監査・低）
    if ((ms > 0x70000000L))
        ms = 0x70000000L;
    const int slot = job_alloc_slot();
    if ((slot < 0)) {
        io_eprintf(io, "sgsh: too many jobs (max %d)\n", SH_JOBS_MAX);
        return 1;
    }
    sh_job_t *j = (&sh_jobs[slot]);
    memset(j, 0, sizeof *j);
    j->kind = JOB_SLEEP;
    j->id = (sh_next_job_id++);
    j->text = sh_strdup((text ? text : "sleep"));
    j->end_ms = ((SA->ms() + (uint32_t)ms));
    j->rem_ms = (uint32_t)ms;
    if ((mode == SH_LAUNCH_SUSP)) {
        j->state = JOB_SUSPENDED;
        io_printf(io, "[%d] Suspended %s\n", j->id,
                  (j->text ? j->text : "sleep"));
        return 0;
    }
    if ((mode == SH_LAUNCH_BG)) {
        j->state = JOB_RUN;
        io_printf(io, "[%d] %s &\n", j->id, (j->text ? j->text : "sleep"));
        return 0;
    }
    j->state = JOB_RUN;
    return job_wait_fg(j, io);
}

bool sh_bg_child_active(void) {
    for (int i = 0; (i < SH_JOBS_MAX); (i++)) {
        if ((((sh_jobs[i].kind != JOB_FREE) &&
              (sh_jobs[i].kind != JOB_SLEEP)) &&
             job_is_alive((&sh_jobs[i]))))
            return true;
    }
    return false;
}

// 「いまのジョブ」の指定（NULL・空・% / %% / %+）か
static bool job_spec_current(const char *spec) {
    if (((!spec) || (!spec[0])))
        return true;
    return ((((!strcmp(spec, "%")) || (!strcmp(spec, "%%"))) ||
             (!strcmp(spec, "%+"))));
}

// いまのジョブ: pref の状態の最新、無ければどれでも最新
static sh_job_t *job_current(int pref) {
    sh_job_t *best = NULL, *any = NULL;
    for (int i = 0; (i < SH_JOBS_MAX); (i++)) {
        sh_job_t *j = (&sh_jobs[i]);
        if ((j->kind == JOB_FREE))
            continue;
        if (((!any) || (j->id > any->id)))
            any = j;
        if ((((pref >= 0) && ((int)j->state == pref)) &&
             ((!best) || (j->id > best->id))))
            best = j;
    }
    return ((best ? best : any));
}

// ジョブ指定（NULL / % / %% / %+ / 番号 / %番号）からジョブを探す
// pref: -1 = どれでも最新, JOB_RUN = 実行中優先,
//       JOB_SUSPENDED = サスペンド中優先
static sh_job_t *job_find(const char *spec, int pref, io_t *io,
                          const char *cmd) {
    if (job_spec_current(spec)) {
        sh_job_t *r = job_current(pref);
        if ((!r))
            io_eprintf(io, "%s: no current job\n", cmd);
        return r;
    }
    const char *p = (((spec[0] == '%') ? (spec + 1) : spec));
    if ((!p[0])) {
        io_eprintf(io, "%s: invalid job spec '%s'\n", cmd, spec);
        return NULL;
    }
    char *end = NULL;
    const long id = strtol(p, (&end), 10);
    if ((((!end) || ((*end) != 0)) || (id <= 0))) {
        io_eprintf(io, "%s: invalid job id '%s'\n", cmd, spec);
        return NULL;
    }
    for (int i = 0; (i < SH_JOBS_MAX); (i++)) {
        if (((sh_jobs[i].kind != JOB_FREE) && (sh_jobs[i].id == (int)id)))
            return (&sh_jobs[i]);
    }
    io_eprintf(io, "%s: no such job [%ld]\n", cmd, id);
    return NULL;
}

// プロンプトに戻るたびに呼ぶ: 実行中ジョブの出力を流し、終わったものを片づける
void sh_bg_poll(void) {
    for (int i = 0; (i < SH_JOBS_MAX); (i++)) {
        sh_job_t *j = (&sh_jobs[i]);
        if ((j->kind == JOB_FREE))
            continue;
        if (j->c) {
            drain_one(j->c, false);
            drain_one(j->c, true);
        }
        if (((j->stopping && j->stop_ms) &&
             ((SA->ms() - j->stop_ms) > 2000u))) {
            job_stop_impl(j, true);
            j->stop_ms = 0;
        }
        if ((!job_is_alive(j)))
            (void)job_reap(j, true, NULL);
    }
}

int sh_job_fg(const char *spec, io_t *io) {
    sh_bg_poll();
    sh_job_t *j = job_find(spec, -1, io, "fg");
    if ((!j))
        return 1;
    io_printf(io, "[%d] %s\n", j->id, (j->text ? j->text : ""));
    return job_wait_fg(j, io);
}

int sh_job_bg(const char *spec, io_t *io) {
    sh_bg_poll();
    sh_job_t *j = job_find(spec, JOB_SUSPENDED, io, "bg");
    if ((!j))
        return 1;
    if ((j->state != JOB_SUSPENDED)) {
        io_printf(io, "[%d] already running: %s\n", j->id,
                  (j->text ? j->text : ""));
        return 0;
    }
    if ((!job_resume_impl(j))) {
        io_eprintf(io, "bg: failed to resume [%d]\n", j->id);
        return 1;
    }
    io_printf(io, "[%d] Running %s &\n", j->id, (j->text ? j->text : ""));
    return 0;
}

int sh_job_suspend(const char *spec, io_t *io) {
    sh_bg_poll();
    sh_job_t *j = job_find(spec, JOB_RUN, io, "suspend");
    if ((!j))
        return 1;
    if ((j->state == JOB_SUSPENDED)) {
        io_printf(io, "[%d] already suspended: %s\n", j->id,
                  (j->text ? j->text : ""));
        return 0;
    }
    if ((!job_suspend_impl(j))) {
        io_eprintf(io, "suspend: failed to suspend [%d]\n", j->id);
        return 1;
    }
    io_printf(io, "[%d] Suspended %s\n", j->id, (j->text ? j->text : ""));
    return 0;
}

int sh_job_ends(const char *spec, bool force, io_t *io) {
    sh_bg_poll();
    sh_job_t *j = job_find(spec, -1, io, "ends");
    if ((!j))
        return 1;
    const int id = j->id;
    char name[128];
    snprintf(name, sizeof name, "%s", (j->text ? j->text : ""));
    job_stop_impl(j, force);
    const uint32_t t0 = SA->ms();
    while ((((j->kind != JOB_FREE) && job_is_alive(j)) &&
            ((SA->ms() - t0) < 500u))) {
        if (j->c) {
            drain_one(j->c, false);
            drain_one(j->c, true);
        }
        (void)mb_sleep_us(5000);
    }
    if (((j->kind != JOB_FREE) && (!job_is_alive(j))))
        (void)job_reap(j, false, io);
    io_printf(io, "[%d] Ended %s\n", id, name);
    return 0;
}

static bool has_running_jobs(void) {
    for (int i = 0; (i < SH_JOBS_MAX); (i++))
        if (((sh_jobs[i].kind != JOB_FREE) && (sh_jobs[i].state == JOB_RUN)))
            return true;
    return false;
}

int sh_bg_wait(const char *spec, io_t *io) {
    sh_bg_poll();
    if ((spec && spec[0])) {
        sh_job_t *j = job_find(spec, -1, io, "wait");
        if ((!j))
            return 1;
        if ((j->state == JOB_SUSPENDED)) {
            io_eprintf(
                io, "wait: job [%d] is suspended (use fg or bg/resume first)\n",
                j->id);
            return 1;
        }
        for (;;) {
            sh_bg_poll();
            if (((j->kind == JOB_FREE) || (j->state != JOB_RUN)))
                break;
            if (sh_intr())
                break;
            (void)mb_sleep_us(10000);
        }
        return 0;
    }
    while (has_running_jobs()) {
        sh_bg_poll();
        if ((!has_running_jobs()))
            break;
        if (sh_intr())
            break; // Ctrl-C は待つのをやめるだけ（仕事は続く）
        (void)mb_sleep_us(10000);
    }
    return 0;
}

void sh_bg_list(io_t *io) {
    sh_bg_poll();
    bool any = false;
    for (int i = 0; (i < SH_JOBS_MAX); (i++)) {
        sh_job_t *j = (&sh_jobs[i]);
        if ((j->kind == JOB_FREE))
            continue;
        any = true;
        const char *st =
            (((j->state == JOB_SUSPENDED) ? "Suspended" : "Running"));
        if ((j->kind == JOB_SLEEP)) {
            const uint32_t rem = (((j->state == JOB_SUSPENDED)
                                       ? j->rem_ms
                                       : (((int32_t)(j->end_ms - SA->ms()) > 0)
                                              ? (uint32_t)(j->end_ms - SA->ms())
                                              : 0u)));
            io_printf(io, "[%d] %-9s %-6s %s (%lu.%lus left)\n", j->id, st,
                      job_kind_name(j->kind), (j->text ? j->text : "sleep"),
                      (unsigned long)(rem / 1000u),
                      (unsigned long)((rem % 1000u) / 100u));
        } else {
            io_printf(io, "[%d] %-9s %-6s %s\n", j->id, st,
                      job_kind_name(j->kind), (j->text ? j->text : ""));
        }
    }
    if ((!any))
        io_puts(io, "no jobs\n");
}

// 背景の仕事が終わるのを ms まで待つ（出力は流し、終わったものは片づける）
static void bg_wait(uint32_t ms) {
    const uint32_t t0 = SA->ms();
    while ((sh_bg_child_active() && ((SA->ms() - t0) < ms))) {
        sh_bg_poll();
        (void)mb_sleep_us(10000);
    }
    sh_bg_poll();
}

// 残ったジョブの枠を返す（言語インスタンス枠も返却する）
static void job_force_release(sh_job_t *j) {
    if ((j->kind == JOB_PYTHON))
        py_child_release(j->inst_id);
    else if ((j->kind == JOB_RUBY))
        rb_child_release(j->inst_id);
    else if (((j->kind == JOB_SGX) || (j->kind == JOB_BASIC)))
        sgx_prog_release(j->prog_id);
    if (j->cap)
        sh_free(j->cap);
    if (j->c)
        sh_free(j->c);
    sh_free(j->text);
    memset(j, 0, sizeof *j);
}

// シェルを終えるとき: サスペンド中を含む全ジョブに停止を出し、2 秒まで待つ
void sh_bg_shutdown(void) {
    for (int i = 0; (i < SH_JOBS_MAX); (i++)) {
        if ((sh_jobs[i].kind != JOB_FREE))
            job_stop_impl((&sh_jobs[i]), false);
    }
    bg_wait(2000u);
    for (int i = 0; (i < SH_JOBS_MAX); (i++)) {
        if (((sh_jobs[i].kind != JOB_FREE) && job_is_alive((&sh_jobs[i]))))
            job_stop_impl((&sh_jobs[i]), true);
    }
    bg_wait(1000u);
    // タイムアウト後に残ったスロットも必ず release して言語インスタンス枠を
    // 返却する（2026-11-24）
    for (int i = 0; (i < SH_JOBS_MAX); (i++)) {
        if ((sh_jobs[i].kind != JOB_FREE))
            job_force_release((&sh_jobs[i]));
    }
}
