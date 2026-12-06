// mruby 複数インスタンス同時実行用の VM ごとの状態（2026-11-24）。
// mrb->ud に格納し、各バインディング（rbkernel / rbfile / rbmachine / rbmachine_gfx / rbsocket / rbtime）が
// 静的グローバル変数を持たずに複数 mruby VM で完全に独立して動作できるようにする。
#ifndef SGNANO_RUBY_RBVM_INTERNAL_H
#define SGNANO_RUBY_RBVM_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>
#include <mruby.h>
#include "rbfh.h"
#include "rbfs.h"

#define RB_VM_MAX 5u // 0 = ファイラー直接起動、1..4 = シェル / マクロの子 Ruby
#define RB_REQ_DEPTH 8u

typedef struct rb_vm_ctx {
    // rbkernel_mrb.c
    struct RClass *load_error_class;
    char req_dir[RB_REQ_DEPTH][RBFH_PATH];
    unsigned req_depth;
    // rbfile_mrb.c
    struct RClass *cls_io;
    struct RClass *cls_file;
    struct RClass *cls_syserr;
    struct RClass *cls_ioerr;
    struct RClass *cls_errno[RBFS_ENODEV + 1];
    // rbmachine_mrb.c
    struct RClass *cls_fb;
    struct RClass *cls_bm;
    struct RClass *cls_lr;
    uint32_t pad_cur[4];
    uint32_t pad_prev[4];
    // rbmachine_gfx_mrb.c
    struct RClass *gfx_fb;
    struct RClass *gfx_bm;
    struct RClass *gfx_img;
    // rbsocket_mrb.c
    struct RClass *cls_sockerr;
    struct RClass *cls_ssl;
    // rbtime_mrb.c
    struct RClass *cls_time;
} rb_vm_ctx_t;

static inline rb_vm_ctx_t *rb_vm_ctx(mrb_state *mrb) {
#ifdef PICO_ON_DEVICE
    return (rb_vm_ctx_t *)mrb->ud;
#else
    if ((!mrb->ud)) {
        static rb_vm_ctx_t host_fallback_ctx;
        mrb->ud = (&host_fallback_ctx);
    }
    return (rb_vm_ctx_t *)mrb->ud;
#endif
}

int rb_vm_slot(void);

#endif
