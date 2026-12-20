// sgsh の中の口（sh_main.c と sh_cmds.c の間）
#ifndef SGNANO_SH_INT_H
#define SGNANO_SH_INT_H

#include "sh.h"

#define SH_PATH 260u

// 入出力: in は読み口（NULL なら端末で 1 行ずつ打ってもらう）、out / err は書き先（NULL なら端末）
typedef struct {
    const char *in;
    uint32_t in_n, in_pos;
    bool in_eof;
    // パイプの大きな入力（sh_spill.c）。in は in_win の窓で、尽きたら sh_in_more
    sbuf_t *in_more;
    char *in_win;
    uint32_t in_part;
    sbuf_t *out, *err;
    // NULL でないときは端末の代わりにここへ流す（Kernel#system の一時的な文脈。2026-11-03）
    void (*out_cb)(void *user, const char *s, uint32_t n, bool err);
    void *out_user;
} io_t;

void sh_in_pipe(io_t *io, sbuf_t *b); // b（パイプの受け渡し）を入力にする
bool sh_in_more(io_t *io);            // in を読み切った。続きがあれば入れ替える
void sh_in_close(io_t *io);

void io_write(io_t *io, const char *s, uint32_t n);
void io_ewrite(io_t *io, const char *s,
               uint32_t n); // stderr（io->err が NULL なら端末）
void io_puts(io_t *io, const char *s);
void io_printf(io_t *io, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
void io_eprintf(io_t *io, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
bool io_getline(io_t *io, sbuf_t *line); // 改行は付けない。終わりなら false
void io_readall(io_t *io, sbuf_t *all);
bool io_out_tty(const io_t *io);
bool sh_intr(void); // Ctrl-C（ときどきキーを見る）
bool sh_susp(void); // Ctrl-Z（一時停止。2026-11-24）
void sh_clear_intr(void);
void sh_clear_susp(void);
extern bool
    sh_child_busy; // 子の言語を走らせている間（子の stop_req でシェルを終わらせない）
extern volatile bool
    sh_system_mode; // Kernel#system の実行中（言語の子を入れ子にしない。Ruby のタスクが立て、シェルのタスクが読む）
bool sh_draw_ok(void); // 子が画面モード 2〜7 を使っている間は描かない（段 3）
int sh_child_run(const char *abs, int argc, char **argv,
                 io_t *io);
// comrun 組み込みコマンド用: 拡張子を問わず（.bin・OS-9 の拡張子なしなども）comrun で走らせる
int sh_child_run_comrun(const char *abs, int argc, char **argv, io_t *io); // 子の言語（段 2）
// 言語のプログラムをつないで流す（2026-11-03）。前の段の出力を次の段の入力へ、PSRAM の固定プールで渡す。
typedef struct {
    const char *path;
    int argc;
    char **argv;
    const char *text;
    uint32_t text_len;
} sh_pipe_cmd_t;
int sh_child_pipeline_run(const sh_pipe_cmd_t *cmds, int n, io_t *io,
                          bool *finished);
void sh_pipe_reset(void); // シェルの入口で呼ぶ（前の回の PSRAM の番地を捨てる）

// 統一ジョブ管理（2026-11-24 拡張）: フォアグラウンド・バックグラウンド・サスペンド起動と fg / bg / suspend / resume / ends
typedef enum {
    SH_LAUNCH_FG = 0,
    SH_LAUNCH_BG,
    SH_LAUNCH_SUSP
} sh_launch_mode_t;
extern sh_launch_mode_t
    sh_next_launch_mode; // start / detach / & が言語コマンドへ起動方式を渡す（sh_lang_run で消費）
void sh_jobs_reset(void);   // シェルの入口で呼ぶ
bool sh_jobs_hold_fb(void); // サスペンド／背景ジョブが FB を保持しているか
int sh_job_start_file(const char *abs, int argc, char **argv,
                      sh_launch_mode_t mode, io_t *io);
int sh_job_start_sleep(long ms, const char *text, sh_launch_mode_t mode,
                       io_t *io);
void sh_bg_poll(void); // 出力を流し、終わったジョブを片づける
int sh_bg_wait(const char *spec, io_t *io);     // wait [id | %id]
void sh_bg_list(io_t *io);                      // jobs
int sh_job_fg(const char *spec, io_t *io);      // fg [id | %id]
int sh_job_bg(const char *spec, io_t *io);      // bg / resume [id | %id]
int sh_job_suspend(const char *spec, io_t *io); // suspend / stop [id | %id]
int sh_job_ends(const char *spec, bool force,
                io_t *io);     // ends [-9|-f] id | %id
bool sh_bg_child_active(void); // 背景・サスペンド中の言語の子がいるか
void sh_bg_shutdown(void);     // シェルを終えるとき
int sh_launch_argv(sh_launch_mode_t mode, int argc, char **argv,
                   io_t *io); // start / detach / & 共通起動（sh_main.c）

// 段 4: 言語のコマンド（mruby / micropython / sgbasic）の共通の口
typedef enum {
    SH_LANG_RUBY,
    SH_LANG_PYTHON,
    SH_LANG_BASIC,
    SH_LANG_SGX,
    SH_LANG_COM
} sh_lang_t;
typedef struct {
    sh_lang_t lang;
    const char *path; // ファイル（text / repl のときは NULL）
    uint32_t size;
    const char *text; // -e / -c のソース
    uint32_t text_len;
    const char *name; // 表示名・Ruby/Python の argv[0]
    const char *cwd;
    const char *out_path; // mrbc / sgbc の出力
    const char *const
        *argv; // Ruby/Python: ARGV / sys.argv（argv[0] はプログラム名）
    int argc;
    const char *const *
        basic_argv; // SG BASIC: sgbasic_main に渡す argv（argv[0] はファイルか -e）
    int basic_argc;
    const uint8_t *image; // ファームに埋め込んだ SGX の像（SGCALC。2026-11-04）
    uint32_t image_n;
    bool repl;         // 引数なしの REPL / 直接モード
    bool check_only;   // 文法だけ（-c）
    bool compile_only; // コンパイルして out_path へ（mrbc / sgbc）
    bool repl_after;   // -i
} sh_lang_opts_t;
int sh_lang_run(const sh_lang_opts_t *o, io_t *io);

typedef int (*sh_cmd_fn)(int argc, char **argv, io_t *io);
typedef struct {
    const char *name;
    sh_cmd_fn fn;
    const char *help;
} sh_cmd_t;
const sh_cmd_t *sh_find_cmd(const char *name);
// 段 4 の言語コマンド（src/shell/sh_lang.c）
int c_mruby(int argc, char **argv, io_t *io);
int c_mirb(int argc, char **argv, io_t *io);
int c_mrbc(int argc, char **argv, io_t *io);
int c_micropython(int argc, char **argv, io_t *io);
int c_mpy_cross(int argc, char **argv, io_t *io);
int c_sgbasic(int argc, char **argv, io_t *io);
int c_sgcalc(int argc, char **argv, io_t *io);
int c_tracker(int argc, char **argv, io_t *io);
int c_sgbc(int argc, char **argv, io_t *io);
extern const sh_cmd_t sh_cmds[];
extern const unsigned sh_ncmds;

// ファイル
int sh_read_file(const char *abs, char **data,
                 uint32_t *len); // 0 か SGX_E*（data は sh_alloc、後ろに 0）
int sh_write_file(const char *abs, const char *data, uint32_t len);
bool sh_stat(const char *abs, sgx_stat_t *st);
const char *sh_strerror(int e);
// 圧縮と書庫のコマンド（sh_arc.c、2026-11-17。SGX ABI 5.12 の arc_*）
int c_compress1(int argc, char **argv,
                io_t *io); // gzip gunzip bzip2 bunzip2 xz unxz lzma unlzma
int c_zip(int argc, char **argv, io_t *io);
int c_unzip(int argc, char **argv, io_t *io);
int c_7z(int argc, char **argv, io_t *io);
int c_tar(int argc, char **argv, io_t *io);
// POSIX IPC のコマンド（sh_ipc.c、2026-12-12。src/ipc/ipc.h）
int c_ipcs(int argc, char **argv, io_t *io);
int c_ipcrm(int argc, char **argv, io_t *io);
int c_shm(int argc, char **argv, io_t *io);
int c_mq(int argc, char **argv, io_t *io);
int c_sem(int argc, char **argv, io_t *io);
// POSIX 互換ビルトイン（sh_posix.c、2026-12-14）
int c_command(int argc, char **argv, io_t *io);
int c_getopts(int argc, char **argv, io_t *io);
int c_hash(int argc, char **argv, io_t *io);
int c_kill(int argc, char **argv, io_t *io);
int c_read(int argc, char **argv, io_t *io);
int c_test(int argc, char **argv, io_t *io);
int c_umask(int argc, char **argv, io_t *io);
uint16_t sh_umask(void);
void sh_posix_reset(void);
const char *sh_cwd(void);
bool sh_chdir(const char *abs);
void sh_basename(const char *path, char *out, unsigned max);
void sh_dirname(const char *path, char *out, unsigned max);
bool sh_wild_match(const char *pat,
                   const char *s); // * ? [..]（大文字小文字を区別しない）

// 変数
const char *sh_getvar(
    const char *
        name); // シェルの変数（語は空白でつなぐ）、無ければ環境変数、無ければ NULL
void sh_setvar(const char *name, int n, char **v);
void sh_setvar1(const char *name, const char *v);
bool sh_unsetvar(const char *name);
void sh_list_vars(io_t *io);
const char *sh_getenv(const char *name);
void sh_setenv(const char *name, const char *v);
bool sh_unsetenv(const char *name);
void sh_list_env(io_t *io);
bool sh_alias_set(const char *name, const char *text);
bool sh_alias_unset(const char *name);
const char *sh_alias_get(const char *name);
void sh_list_alias(io_t *io);

// 実行
int sh_run_text(const char *text,
                io_t *io); // 1 行（; | && || を含む）を走らせる
int sh_source(const char *abs, io_t *io);
void sh_request_exit(int code);
void sh_time_parts(uint64_t utc_us, int *y, int *mo, int *d, int *h, int *mi,
                   int *s, int *wd); // 日本時間
extern int sh_status;
extern bool sh_child_owns_screen;

#endif
