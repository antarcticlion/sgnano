// sgcc_target.c — マルチターゲット抽象化レジストリ (MIT License)
// 2026-12-14
//   初期登録は m33-sgx のみ。将来 riscv32 / x86_64 等を追加する場合は
//   target_xxx.c を実装し、sgcc_targets_init() から sgcc_target_register() を呼ぶ。
#include "sgcc.h"
#include <string.h>

#define SGCC_MAX_TARGETS 16

static const sgcc_target_t *g_targets[SGCC_MAX_TARGETS];
static int g_n_targets = 0;
static bool g_targets_inited = false;

void sgcc_target_register(const sgcc_target_t *t) {
    if (!t || g_n_targets >= SGCC_MAX_TARGETS) return;
    for (int i = 0; i < g_n_targets; i++) {
        if (strcmp(g_targets[i]->name, t->name) == 0) return;
    }
    g_targets[g_n_targets++] = t;
}

void sgcc_targets_init(void) {
    if (g_targets_inited) return;
    g_targets_inited = true;
    sgcc_target_register(&g_sgcc_target_m33);
    sgcc_target_register(&g_sgcc_target_x86);
    sgcc_target_register(&g_sgcc_target_6502);
    sgcc_target_register(&g_sgcc_target_z80);
    sgcc_target_register(&g_sgcc_target_68000);
    sgcc_target_register(&g_sgcc_target_68000_os9);
    sgcc_target_register(&g_sgcc_target_68000_human);
    sgcc_target_register(&g_sgcc_target_68000_cpm);
}

const sgcc_target_t *sgcc_target_find(const char *name) {
    sgcc_targets_init();
    if (!name || !*name) return sgcc_target_default();
    for (int i = 0; i < g_n_targets; i++) {
        if (strcmp(g_targets[i]->name, name) == 0) return g_targets[i];
    }
    if (strcmp(name, "cpm65") == 0 || strcmp(name, "cpm65-6502") == 0 ||
        strcmp(name, "6502-cpm65") == 0)
        return &g_sgcc_target_6502;
    if (strcmp(name, "cpm80") == 0 || strcmp(name, "cpm-z80") == 0 ||
        strcmp(name, "cpm80-z80") == 0)
        return &g_sgcc_target_z80;
    if (strcmp(name, "m68k") == 0 || strcmp(name, "mc68000") == 0 ||
        strcmp(name, "68k") == 0 || strcmp(name, "m68000") == 0)
        return &g_sgcc_target_68000;
    if (strcmp(name, "os9") == 0 || strcmp(name, "os9-68000") == 0 ||
        strcmp(name, "68000-os9k") == 0 || strcmp(name, "m68k-os9") == 0)
        return &g_sgcc_target_68000_os9;
    if (strcmp(name, "human68k") == 0 || strcmp(name, "human68k-68000") == 0 ||
        strcmp(name, "68000-human68k") == 0 || strcmp(name, "x68000") == 0 ||
        strcmp(name, "68000-x") == 0)
        return &g_sgcc_target_68000_human;
    if (strcmp(name, "cpm68k") == 0 || strcmp(name, "cpm-68k") == 0 ||
        strcmp(name, "68000-cpm68k") == 0 || strcmp(name, "68000-cpm-68k") == 0)
        return &g_sgcc_target_68000_cpm;
    return NULL;
}

const sgcc_target_t *sgcc_target_default(void) {
    sgcc_targets_init();
    return g_n_targets > 0 ? g_targets[0] : NULL;
}

int sgcc_target_count(void) {
    sgcc_targets_init();
    return g_n_targets;
}

const sgcc_target_t *sgcc_target_get(int idx) {
    sgcc_targets_init();
    if (idx < 0 || idx >= g_n_targets) return NULL;
    return g_targets[idx];
}
