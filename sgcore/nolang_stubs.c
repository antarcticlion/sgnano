// sgcore 言語無し構成（SGCORE_NO_LANGS=1）用の最小スタブ（2026-12-21）。
// SG BASIC / MicroPython / mruby を省いた SGX 専用軽量構成で、
// シェルのジョブ制御（Ctrl-C / Ctrl-Z）はそのまま生かし、3 言語呼び出しのみ安全に拒否する。
#include "sgcore.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "python/pyrun.h"
#include "ruby/rbchild.h"
#include "ruby/rbterm.h"

static volatile bool rb_shell_busy;
static volatile bool rb_shell_stop;
static volatile bool rb_shell_susp;

void py_init(void) {
}
void rb_init(void) {
}

const void *py_ipc_owner(void) {
    return NULL;
}
int py_open_child_ex(const py_child_opts_t *o, const char **why) {
    (void)o;
    if (why)
        *why = "MicroPython is not included in this build";
    return -1;
}
bool py_child_active(int id) {
    (void)id;
    return false;
}
int py_child_code(int id) {
    (void)id;
    return 1;
}
void py_child_stop(int id) {
    (void)id;
}
void py_child_force_stop(int id) {
    (void)id;
}
bool py_child_suspend(int id) {
    (void)id;
    return false;
}
bool py_child_resume(int id) {
    (void)id;
    return false;
}
void py_child_set_fg(int id) {
    (void)id;
}
void py_child_release(int id) {
    (void)id;
}

bool rb_stop_requested(void) {
    return false;
}
void rb_request_stop(void) {
}
void rb_stop_point(void) {
}
bool rb_child_is_background(void) {
    return false;
}
int rb_child_open_ex(const rb_child_opts_t *o, const char **why) {
    (void)o;
    if (why)
        *why = "mruby is not included in this build";
    return -1;
}
bool rb_child_active(int id) {
    (void)id;
    return false;
}
int rb_child_code(int id) {
    (void)id;
    return 1;
}
void rb_child_stop(int id) {
    (void)id;
}
void rb_child_force_stop(int id) {
    (void)id;
}
bool rb_child_suspend(int id) {
    (void)id;
    return false;
}
bool rb_child_resume(int id) {
    (void)id;
    return false;
}
bool rb_child_suspended(int id) {
    (void)id;
    return false;
}
void rb_child_set_fg(int id) {
    (void)id;
}
void rb_child_reset_stop(void) {
}
bool rb_child_take_output(int id, const char **path, uint8_t **buf,
                          uint32_t *len) {
    (void)id, (void)path, (void)buf, (void)len;
    return false;
}
void rb_child_output_done(int id) {
    (void)id;
}
void rb_child_release(int id) {
    (void)id;
}

int sgbasic_builtin_main(const void *api, int argc, char **argv) {
    (void)api, (void)argc, (void)argv;
    rbterm_puts_err("sgbasic: not included in this build\n");
    return 1;
}

void rb_shell_child_busy(bool on) {
    rb_shell_busy = on;
}
bool rb_shell_is_child_busy(void) {
    return rb_shell_busy;
}
bool rb_take_shell_child_stop(void) {
    const bool v = rb_shell_stop;
    rb_shell_stop = false;
    return v;
}
bool rb_take_shell_child_susp(void) {
    const bool v = rb_shell_susp;
    rb_shell_susp = false;
    return v;
}
void rb_shell_post_stop(void) {
    rb_shell_stop = true;
}
void rb_shell_post_susp(void) {
    rb_shell_susp = true;
}
