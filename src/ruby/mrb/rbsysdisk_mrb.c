// SystemDrive（2026-11-02）: システムのドライブ S: の空き容量・クラスタの地図・デフラグ・空きの 0 クリア。
// 中身は src/storage/sysdisk.c の sysdisk_*。デフラグは 1 回の step で 4KB のブロックを 1 つだけ書くので、
// Ruby の画面（モード 7）を止めずに進められる。使い方は samples/ruby/defrag.rb。
#include <mruby.h>
#include <mruby/array.h>
#include <mruby/string.h>
#include "storage/sysdisk.h"

// SystemDrive.clusters / free_clusters / free_bytes: sysdisk_* をそのまま返す（4MB の S: は 32 ビットの mrb_int に収まる）
static mrb_value s_clusters(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_int_value(mrb, (mrb_int)sysdisk_clusters());
}
static mrb_value s_free_clusters(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_int_value(mrb, (mrb_int)sysdisk_free_clusters());
}
static mrb_value s_free_bytes(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_int_value(mrb, (mrb_int)sysdisk_free_bytes());
}

// 1 クラスタ 1 バイトの String（0 = 空き、1 = 使用）。画面の地図を描くのに使う
static mrb_value s_map(mrb_state *mrb, mrb_value self) {
    (void)self;
    uint8_t map[1024];
    const unsigned n = sysdisk_clusters();
    if ((((!n) || (n > sizeof map)) || (!sysdisk_cluster_map(map, n))))
        return mrb_nil_value();
    return mrb_str_new(mrb, (const char *)map, n);
}

// 始め: [ファイルの数, 動かす中身のクラスタ数]。始められなければ nil
static mrb_value s_defrag_start(mrb_state *mrb, mrb_value self) {
    (void)self;
    uint32_t files, clusters;
    if ((!sysdisk_defrag_start((&files), (&clusters))))
        return mrb_nil_value();
    const mrb_value v[2] = {mrb_int_value(mrb, (mrb_int)files),
                            mrb_int_value(mrb, (mrb_int)clusters)};
    return mrb_ary_new_from_values(mrb, 2, v);
}

// エンフラグ: 2 クラスタ以上のファイルをランダムに切り裂く。返す形は defrag と同じ
static mrb_value s_enfrag_start(mrb_state *mrb, mrb_value self) {
    (void)self;
    uint32_t files, clusters;
    if ((!sysdisk_enfrag_start((&files), (&clusters))))
        return mrb_nil_value();
    const mrb_value v[2] = {mrb_int_value(mrb, (mrb_int)files),
                            mrb_int_value(mrb, (mrb_int)clusters)};
    return mrb_ary_new_from_values(mrb, 2, v);
}
static mrb_value s_enfrag_step(mrb_state *mrb, mrb_value self) {
    (void)self;
    uint32_t done, total, done_files, files;
    mrb_bool finished;
    if ((!sysdisk_enfrag_step((&done), (&total), (&done_files), (&files),
                              (&finished))))
        return mrb_nil_value();
    const mrb_value v[5] = {
        mrb_int_value(mrb, (mrb_int)done), mrb_int_value(mrb, (mrb_int)total),
        mrb_int_value(mrb, (mrb_int)done_files),
        mrb_int_value(mrb, (mrb_int)files), mrb_bool_value(finished)};
    return mrb_ary_new_from_values(mrb, 5, v);
}
static mrb_value s_enfrag_seed(mrb_state *mrb, mrb_value self) {
    (void)self;
    mrb_int seed;
    mrb_get_args(mrb, "i", (&seed));
    sysdisk_enfrag_seed((uint32_t)seed);
    return mrb_nil_value();
}

// 1 歩: [書いたクラスタ数, 全体, 見終えたファイル数, 全体, 終わったか]
static mrb_value s_defrag_step(mrb_state *mrb, mrb_value self) {
    (void)self;
    uint32_t done, total, done_files, files;
    mrb_bool finished;
    if ((!sysdisk_defrag_step((&done), (&total), (&done_files), (&files),
                              (&finished))))
        return mrb_nil_value();
    const mrb_value v[5] = {
        mrb_int_value(mrb, (mrb_int)done), mrb_int_value(mrb, (mrb_int)total),
        mrb_int_value(mrb, (mrb_int)done_files),
        mrb_int_value(mrb, (mrb_int)files), mrb_bool_value(finished)};
    return mrb_ary_new_from_values(mrb, 5, v);
}

static mrb_value s_zero_start(mrb_state *mrb, mrb_value self) {
    (void)self;
    uint32_t clusters;
    if ((!sysdisk_zero_start((&clusters))))
        return mrb_nil_value();
    return mrb_int_value(mrb, (mrb_int)clusters);
}
static mrb_value s_zero_step(mrb_state *mrb, mrb_value self) {
    (void)self;
    uint32_t done, total;
    mrb_bool finished;
    if ((!sysdisk_zero_step((&done), (&total), (&finished))))
        return mrb_nil_value();
    const mrb_value v[3] = {mrb_int_value(mrb, (mrb_int)done),
                            mrb_int_value(mrb, (mrb_int)total),
                            mrb_bool_value(finished)};
    return mrb_ary_new_from_values(mrb, 3, v);
}

static mrb_value s_active(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    return mrb_bool_value(sysdisk_work_active());
}
static mrb_value s_abort(mrb_state *mrb, mrb_value self) {
    (void)mrb;
    (void)self;
    sysdisk_work_abort();
    return mrb_nil_value();
}

bool rbsysdisk_mrb_init(mrb_state *mrb) {
    struct RClass *c = mrb_define_class(mrb, "SystemDrive", mrb->object_class);
    mrb_define_const(mrb, c, "CLUSTERS",
                     mrb_int_value(mrb, (mrb_int)sysdisk_clusters()));
    mrb_define_const(mrb, c, "CLUSTER_BYTES",
                     mrb_int_value(mrb, (mrb_int)SYSDISK_BLOCK));
    mrb_define_const(mrb, c, "TOTAL_BYTES",
                     mrb_int_value(mrb, (mrb_int)((uint64_t)sysdisk_clusters() *
                                                  SYSDISK_BLOCK)));
    mrb_define_class_method(mrb, c, "clusters", s_clusters, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "free_clusters", s_free_clusters,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "free_bytes", s_free_bytes,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "map", s_map, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "defrag_start", s_defrag_start,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "defrag_step", s_defrag_step,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "enfrag_start", s_enfrag_start,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "enfrag_step", s_enfrag_step,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "enfrag_seed", s_enfrag_seed,
                            MRB_ARGS_REQ(1));
    mrb_define_class_method(mrb, c, "zero_start", s_zero_start,
                            MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "zero_step", s_zero_step, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "active?", s_active, MRB_ARGS_NONE());
    mrb_define_class_method(mrb, c, "abort", s_abort, MRB_ARGS_NONE());
    return true;
}
