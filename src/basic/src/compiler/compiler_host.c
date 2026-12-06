/*
 * compiler_host.c - program/bytecode loading interface used by the VM
 */
#include "sgbasic/compiler.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool host_load(void *ctx, const char *path) {
    CompilerHost *h = ctx;
    return compiler_load_and_set(h, path);
}

static bool host_save(void *ctx, const char *path) {
    CompilerHost *h = ctx;
    return prog_save_ascii(h->program, h->vm->target, path);
}

static bool host_merge(void *ctx, const char *path) {
    CompilerHost *h = ctx;
    return prog_merge_ascii(h->program, h->vm->target, path);
}

static void host_list(void *ctx, int start, int end) {
    CompilerHost *h = ctx;
    prog_list(h->program, h->vm, start, end);
}

static bool host_new(void *ctx) {
    CompilerHost *h = ctx;
    prog_clear(h->program);
    return true;
}

static bool host_delete(void *ctx, int start, int end) {
    CompilerHost *h = ctx;
    prog_delete_range(h->program, start, end);
    return true;
}

void compiler_install_host(VM *vm, CompilerHost *host) {
    memset((&vm->host), 0, sizeof(vm->host));
    vm->host.ctx = host;
    vm->host.load_replace = host_load;
    vm->host.save = host_save;
    vm->host.merge = host_merge;
    vm->host.list = host_list;
    vm->host.new_program = host_new;
    vm->host.delete_range = host_delete;
}

bool compiler_load_program(CompilerHost *h, const char *path) {
    if (code_file_magic(h->vm->target, path)) {
        char err[160];
        Code *code = code_read_file(h->vm->target, path, err, sizeof(err));
        if ((!code))
            return false;
        vm_set_code(h->vm, code);
        h->from_bytecode = true;
        return true;
    }
    h->from_bytecode = false;
    if ((!prog_load_ascii(h->program, h->vm->target, path)))
        return false;
    return compiler_compile_and_set(h);
}

bool compiler_load_and_set(CompilerHost *h, const char *path) {
    return compiler_load_program(h, path);
}

bool compiler_compile_and_set(CompilerHost *h) {
    Code *code = compiler_compile(h->program, h->vm);
    vm_set_code(h->vm, code);
    return true;
}

void compiler_clear_program(CompilerHost *h) {
    prog_clear(h->program);
}
