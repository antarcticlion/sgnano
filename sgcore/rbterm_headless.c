// sgcore のヘッドレス端末層（2026-12-20）。
// MicroPython・mruby・SGX が共通で使う rbterm_* の口を SMP セーフに提供し、
// タスクごとの sink（パイプやリダイレクト）またはシリアル端末へ出力を振り分ける。
#include "sgcore.h"
#include <m33beatos.h>
#include <string.h>
#include "ruby/rbterm.h"

#define RBTERM_MAX_SINKS 32u

typedef struct {
    const struct mb_task *task;
    rbterm_sink_t sink;
} task_sink_t;

static mb_mutex_t mx;
static bool mx_ready;
static rbterm_sink_t global_sink;
static task_sink_t task_sinks[RBTERM_MAX_SINKS];
static uint32_t cur_attr = RBTERM_DEFAULT_ATTR;
static unsigned cur_rows = RBTERM_ROWS;
static unsigned cur_x, cur_y;

static char *cap_buf;
static unsigned cap_size, cap_len;
static bool cap_over;

static void rlock(void) {
    if (mx_ready)
        mb_mutex_lock_always((&mx));
}
static void runlock(void) {
    if (mx_ready)
        (void)mb_mutex_unlock((&mx));
}

void rbterm_init(void) {
    mb_mutex_init((&mx), "rbterm");
    mx_ready = true;
}

static void tty_out(const char *s, unsigned n) {
    if (((!s) || (!n)))
        return;
    unsigned i = 0;
    while ((i < n)) {
        unsigned j = i;
        while (((j < n) && (s[j] != '\n')))
            j++;
        if ((j > i))
            con_shell_write((s + i), (j - i));
        if ((j < n)) {
            if (((j == 0u) || (s[(j - 1u)] != '\r')))
                con_shell_write("\r\n", 2u);
            else
                con_shell_write("\n", 1u);
            j++;
        }
        i = j;
    }
}

static bool find_sink(rbterm_sink_t *out) {
    const struct mb_task *me = mb_self();
    rlock();
    if (me) {
        for (unsigned i = 0; (i < RBTERM_MAX_SINKS); (i++)) {
            if ((task_sinks[i].task == me)) {
                *out = task_sinks[i].sink;
                runlock();
                return true;
            }
        }
    }
    *out = global_sink;
    runlock();
    return ((out->out != NULL) || (out->in != NULL));
}

void rbterm_set_sink(rbterm_out_fn out, rbterm_in_fn in, void *user) {
    rlock();
    global_sink.out = out;
    global_sink.in = in;
    global_sink.user = user;
    runlock();
}

void rbterm_bind_task(const struct mb_task *task, rbterm_out_fn out,
                      rbterm_in_fn in, void *user) {
    if ((!task))
        return;
    rlock();
    int empty = -1;
    for (unsigned i = 0; (i < RBTERM_MAX_SINKS); (i++)) {
        if ((task_sinks[i].task == task)) {
            task_sinks[i].sink.out = out;
            task_sinks[i].sink.in = in;
            task_sinks[i].sink.user = user;
            runlock();
            return;
        }
        if (((empty < 0) && (!task_sinks[i].task)))
            empty = (int)i;
    }
    if ((empty >= 0)) {
        task_sinks[empty].task = task;
        task_sinks[empty].sink.out = out;
        task_sinks[empty].sink.in = in;
        task_sinks[empty].sink.user = user;
    }
    runlock();
}

void rbterm_unbind_task(const struct mb_task *task) {
    if ((!task))
        return;
    rlock();
    for (unsigned i = 0; (i < RBTERM_MAX_SINKS); (i++)) {
        if ((task_sinks[i].task == task)) {
            task_sinks[i].task = NULL;
            task_sinks[i].sink.out = NULL;
            task_sinks[i].sink.in = NULL;
            task_sinks[i].sink.user = NULL;
            break;
        }
    }
    runlock();
}

void rbterm_clear_task_sinks(void) {
    rlock();
    memset(task_sinks, 0, sizeof task_sinks);
    runlock();
}

bool rbterm_sink_active(void) {
    rbterm_sink_t sk;
    (void)find_sink((&sk));
    return (sk.out != NULL);
}

bool rbterm_sink_has_in(void) {
    rbterm_sink_t sk;
    (void)find_sink((&sk));
    return (sk.in != NULL);
}

int rbterm_sink_read(unsigned char *buf, unsigned max) {
    rbterm_sink_t sk;
    (void)find_sink((&sk));
    if ((!sk.in))
        return -1;
    if (((!buf) || (!max)))
        return 0;
    return sk.in(buf, max, sk.user);
}

static void write_ex(const char *s, unsigned n, bool is_err) {
    if (((!s) || (!n)))
        return;
    rbterm_sink_t sk;
    (void)find_sink((&sk));
    if (sk.out) {
        sk.out(s, n, is_err, sk.user);
        return;
    }
    // ヘッドレスでは既にシリアルへ直接出力しているため、終了時の再送用 capture は不要
    // （capture すると sh_child.c の flush_sgx_capture で同じ出力が 2 回出てしまう）
    tty_out(s, n);
}

void rbterm_write(const char *s, unsigned n) {
    write_ex(s, n, false);
}

void rbterm_write_err(const char *s, unsigned n) {
    write_ex(s, n, true);
}

void rbterm_puts(const char *s) {
    if (s)
        rbterm_write(s, (unsigned)strlen(s));
}

void rbterm_puts_err(const char *s) {
    if (s)
        rbterm_write_err(s, (unsigned)strlen(s));
}

void rbterm_echo(const char *s, unsigned n) {
    tty_out(s, n);
}

void rbterm_back(void) {
    con_shell_write("\b \b", 3u);
}

void rbterm_capture_begin(char *buf, unsigned size) {
    rlock();
    cap_buf = buf;
    cap_size = size;
    cap_len = 0;
    cap_over = false;
    runlock();
}

unsigned rbterm_capture_end(bool *overflow) {
    rlock();
    const unsigned n = cap_len;
    const bool ov = cap_over;
    cap_buf = NULL;
    cap_size = 0;
    cap_len = 0;
    cap_over = false;
    runlock();
    if (overflow)
        *overflow = ov;
    return n;
}

bool rbterm_open(void) {
    return true;
}
void rbterm_close(void) {
}
bool rbterm_is_open(void) {
    return true;
}
void rbterm_draw(void) {
}
uint32_t rbterm_attr(void) {
    return cur_attr;
}
void rbterm_set_attr(uint32_t a) {
    cur_attr = a;
}
void rbterm_locate(unsigned x, unsigned y) {
    cur_x = x;
    cur_y = y;
}
void rbterm_cursor(unsigned *x, unsigned *y) {
    if (x)
        *x = cur_x;
    if (y)
        *y = cur_y;
}
void rbterm_clear(uint32_t a) {
    cur_attr = a;
    cur_x = 0;
    cur_y = 0;
}
unsigned rbterm_put_at(unsigned x, unsigned y, const char *s, unsigned n,
                       uint32_t a) {
    (void)x, (void)y, (void)s, (void)a;
    return n;
}
bool rbterm_cell(unsigned x, unsigned y, uint16_t *code, uint32_t *a) {
    (void)x, (void)y;
    if (code)
        *code = ' ';
    if (a)
        *a = cur_attr;
    return false;
}
bool rbterm_set_cell_attr(unsigned x, unsigned y, uint32_t a) {
    (void)x, (void)y, (void)a;
    return false;
}
void rbterm_redraw_all(void) {
}
void rbterm_capture(void) {
}
bool rbterm_set_cell_raw(unsigned x, unsigned y, uint16_t code, uint32_t a) {
    (void)x, (void)y, (void)code, (void)a;
    return false;
}
void rbterm_set_cursor_hint(int x, int y) {
    (void)x, (void)y;
}
void rbterm_ime_cursor(unsigned *x, unsigned *y) {
    rbterm_cursor(x, y);
}
void rbterm_set_rows(unsigned n) {
    if (((n >= 1u) && (n <= RBTERM_RING)))
        cur_rows = n;
}
unsigned rbterm_rows(void) {
    return cur_rows;
}
