// Machine の mruby binding の中で、クラスごとのファイルが共有するもの（2026-10-29 に rbmachine_mrb.c から分割）。
#ifndef SGNANO_RUBY_MRB_RBMACHINE_INTERNAL_H
#define SGNANO_RUBY_MRB_RBMACHINE_INTERNAL_H

#include <mruby.h>
#include <stdint.h>

// 数（Integer か Float。Float は切り捨て）と、引数をちょうど n 個の数で受け取る
int32_t rbm_num(mrb_state *mrb, mrb_value v);
void rbm_nums(mrb_state *mrb, int n, int32_t *out);
int32_t rbm_idx_arg(mrb_state *mrb, int32_t v, int32_t n, const char *what);

// 各クラスのメソッドを定める（クラスそのものは rbmachine_mrb_init が作る）
void rbmachine_fb_init(mrb_state *mrb, struct RClass *cls);
void rbmachine_bitmap_init(mrb_state *mrb, struct RClass *cls);
void rbmachine_lowres_init(mrb_state *mrb, struct RClass *cls);
// FB のプリミティブ描画（2026-11-13）: FrameBuffer・Bitmap にメソッドを足し、Machine::Image と定数を作る
void rbmachine_gfx_init(mrb_state *mrb, struct RClass *machine,
                        struct RClass *fb, struct RClass *bm);

#endif
