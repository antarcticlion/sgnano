// mem.sgx（2026-11-02、2026-12-14 詳細表示へ拡張）:
// メモリの使用状況と各アリーナ（SRAM / PSRAM / appmem / sgsh ヒープ）の詳細一覧。
// S:/sbin/mem.sgx から PATH で呼ぶ。
//   mem [-q | -s | -p | -a | -g | -h]
#include "sgx_api.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern const sgx_api_t *sgx;

#define MEM_WALK_MAX 256u
#define MEM_CAP_SIZE 65536u
#define MEM_VIEW_MAX_LINES 1024u

static char *g_cap;
static uint32_t g_cap_len;

static void out(const char *s) {
    const uint32_t n = (uint32_t)strlen(s);
    if (g_cap) {
        if ((g_cap_len < MEM_CAP_SIZE)) {
            uint32_t w = ((MEM_CAP_SIZE - g_cap_len));
            if ((n < w))
                w = n;
            memcpy((g_cap + g_cap_len), s, w);
            g_cap_len += w;
        }
        return;
    }
    sgx->term_write(s, n);
}

static void view_filer_pager(const sgx_api_t *api, const char *buf,
                             uint32_t len) {
    unsigned cols = api->text_cols();
    unsigned rows = api->text_rows();
    if ((cols < 20u))
        cols = 80u;
    if ((rows < 5u))
        rows = 29u;
    const unsigned body = (rows - 1u);

    uint32_t *ltab = api->psram_alloc(
        (MEM_VIEW_MAX_LINES * 2u * (uint32_t)sizeof(uint32_t)), 4);
    if ((!ltab)) {
        api->term_write(buf, len);
        api->term_write("\n-- press any key to return --", 30u);
        (void)api->key(true);
        return;
    }
    uint32_t *offs = ltab;
    uint32_t *lens = (ltab + MEM_VIEW_MAX_LINES);

    uint32_t nlines = 0;
    uint32_t p = 0;
    while (((p < len) && (nlines < MEM_VIEW_MAX_LINES))) {
        uint32_t e = p;
        while (((e < len) && (buf[e] != '\n')))
            e++;
        offs[nlines] = p;
        lens[nlines] = (e - p);
        nlines++;
        p = ((e < len) ? (e + 1u) : len);
    }

    const uint32_t attr_norm = SGX_T_FG(7);
    const uint32_t attr_head = (SGX_T_FG(6) | SGX_T_BOLD);
    const uint32_t attr_bar = (SGX_T_FG(7) | SGX_T_REVERSE);
    uint32_t top = 0;
    const uint32_t max_top = ((nlines > body) ? (nlines - body) : 0u);

    for (;;) {
        for (unsigned r = 0; (r < body); (r++)) {
            const uint32_t li = (top + r);
            unsigned c = 0;
            if ((li < nlines)) {
                const char *s = (buf + offs[li]);
                const uint32_t sl = lens[li];
                const bool is_hd =
                    ((sl > 0u) && ((s[0] == '[') || (s[0] == 'M')));
                const uint32_t a = (is_hd ? attr_head : attr_norm);
                while (((c < cols) && (c < sl))) {
                    api->text_put(c, r, (uint8_t)s[c], a);
                    c++;
                }
            }
            while ((c < cols)) {
                api->text_put(c, r, ' ', attr_norm);
                c++;
            }
        }
        char bar[96];
        const uint32_t end_l =
            (((top + body) < nlines) ? (top + body) : nlines);
        snprintf(bar, sizeof bar,
                 " mem  lines %lu-%lu/%lu  [Up/Down/PgUp/PgDn/Space  q/ESC:quit]",
                 (unsigned long)(nlines ? (top + 1u) : 0u),
                 (unsigned long)end_l, (unsigned long)nlines);
        unsigned bc = 0;
        while (((bc < cols) && bar[bc])) {
            api->text_put(bc, body, (uint8_t)bar[bc], attr_bar);
            bc++;
        }
        while ((bc < cols)) {
            api->text_put(bc, body, ' ', attr_bar);
            bc++;
        }

        const int k = ((api->key(true) & (~SGX_KEY_UART)));
        if (((((k == 'q') || (k == 'Q')) || (k == SGX_KEY_ESC)) || (k == 3)))
            break;
        if (((k == SGX_KEY_DOWN) || (k == 'j')) || (k == SGX_KEY_ENTER) ||
            (k == '\n')) {
            if ((top < max_top))
                top++;
        } else if (((k == SGX_KEY_UP) || (k == 'k'))) {
            if ((top > 0u))
                top--;
        } else if ((((k == SGX_KEY_PGDN) || (k == ' ')) || (k == 'f'))) {
            const uint32_t step = ((body > 1u) ? (body - 1u) : 1u);
            top = (((top + step) < max_top) ? (top + step) : max_top);
        } else if (((k == SGX_KEY_PGUP) || (k == 'b'))) {
            const uint32_t step = ((body > 1u) ? (body - 1u) : 1u);
            top = ((top > step) ? (top - step) : 0u);
        } else if (((k == SGX_KEY_HOME) || (k == 'g'))) {
            top = 0;
        } else if (((k == SGX_KEY_END) || (k == 'G'))) {
            top = max_top;
        }
    }
    api->psram_free(ltab);
}

static unsigned percent(uint32_t used, uint32_t total) {
    if ((!total))
        return 0;
    return (unsigned)((((uint64_t)used * 100u) + (total / 2u)) / total);
}

static const char *kind_str(uint16_t k) {
    switch (k) {
    case SGX_MEM_BLK_FREE:
        return "free ";
    case SGX_MEM_BLK_PLANE:
        return "plane";
    case SGX_MEM_BLK_FIXED:
        return "fixed";
    case SGX_MEM_BLK_APP_SRAM:
        return "SRAM ";
    case SGX_MEM_BLK_APP_PSRAM:
        return "PSRAM";
    case SGX_MEM_BLK_USED:
        return "used ";
    default:
        return "???? ";
    }
}

static void fmt_size_kb(uint32_t bytes, char *buf, size_t max) {
    if ((bytes >= (1024u * 1024u))) {
        const uint32_t mb10 =
            (uint32_t)((((uint64_t)bytes * 10u) + (512u * 1024u)) /
                       (1024u * 1024u));
        snprintf(buf, max, "%3lu.%luM", (unsigned long)(mb10 / 10u),
                 (unsigned long)(mb10 % 10u));
    } else if ((bytes >= 1024u)) {
        const uint32_t kb10 =
            (uint32_t)((((uint64_t)bytes * 10u) + 512u) / 1024u);
        snprintf(buf, max, "%4lu.%luK", (unsigned long)(kb10 / 10u),
                 (unsigned long)(kb10 % 10u));
    } else {
        snprintf(buf, max, "%5lu B", (unsigned long)bytes);
    }
}

static void print_vmem_arena(const sgx_api_t *api, uint32_t arena,
                             const char *title, sgx_mem_block_t *blks) {
    uint32_t base = 0, limit = 0;
    const uint32_t total =
        api->mem_walk(arena, blks, MEM_WALK_MAX, (&base), (&limit));
    const uint32_t shown = ((total <= MEM_WALK_MAX) ? total : MEM_WALK_MAX);

    uint32_t plane_b = 0, fixed_b = 0, free_b = 0, largest = 0;
    uint32_t n_plane = 0, n_fixed = 0, n_free = 0, n_bad = 0;
    for (uint32_t i = 0; (i < shown); (i++)) {
        if ((blks[i].kind == SGX_MEM_BLK_PLANE)) {
            plane_b += blks[i].size;
            n_plane++;
        } else if ((blks[i].kind == SGX_MEM_BLK_FIXED)) {
            fixed_b += blks[i].size;
            n_fixed++;
        } else if ((blks[i].kind == SGX_MEM_BLK_FREE)) {
            free_b += blks[i].size;
            n_free++;
            if ((blks[i].size > largest))
                largest = blks[i].size;
        }
        if ((blks[i].flags & SGX_MEM_FLAG_GUARD_BAD))
            n_bad++;
    }

    char line[256];
    snprintf(line, sizeof line,
             "\n[%s] 0x%08lX..0x%08lX (%lu B, %lu blocks)\n"
             "  planes: %lu B (%lu)  fixed: %lu B (%lu)  free: %lu B (%lu frags, max %lu B)%s\n",
             title, (unsigned long)base, (unsigned long)limit,
             (unsigned long)(limit - base), (unsigned long)total,
             (unsigned long)plane_b, (unsigned long)n_plane,
             (unsigned long)fixed_b, (unsigned long)n_fixed,
             (unsigned long)free_b, (unsigned long)n_free,
             (unsigned long)largest, (n_bad ? "  !! GUARD BROKEN !!" : ""));
    out(line);

    for (uint32_t i = 0; (i < shown); (i++)) {
        const sgx_mem_block_t *e = (&blks[i]);
        char kb[16];
        fmt_size_kb(e->size, kb, sizeof kb);
        const uint32_t end_a = (e->addr + e->size);
        if ((e->kind == SGX_MEM_BLK_FIXED)) {
            snprintf(line, sizeof line,
                     "  %3lu %s 0x%08lX..0x%08lX %8lu (%s) a=%-3lu %s%s\n",
                     (unsigned long)i, kind_str(e->kind),
                     (unsigned long)e->addr, (unsigned long)end_a,
                     (unsigned long)e->size, kb, (unsigned long)e->align,
                     e->name,
                     ((e->flags & SGX_MEM_FLAG_GUARD_BAD) ? " [BAD]" : ""));
        } else {
            snprintf(line, sizeof line,
                     "  %3lu %s 0x%08lX..0x%08lX %8lu (%s)       %s%s\n",
                     (unsigned long)i, kind_str(e->kind),
                     (unsigned long)e->addr, (unsigned long)end_a,
                     (unsigned long)e->size, kb, e->name,
                     ((e->flags & SGX_MEM_FLAG_GUARD_BAD) ? " [BAD]" : ""));
        }
        out(line);
    }
    if ((total > shown)) {
        snprintf(line, sizeof line, "  ... (%lu more blocks omitted)\n",
                 (unsigned long)(total - shown));
        out(line);
    }
}

static void print_app_arena(const sgx_api_t *api, sgx_mem_block_t *blks) {
    uint32_t base = 0, limit = 0;
    const uint32_t total =
        api->mem_walk(SGX_MEM_ARENA_APP, blks, MEM_WALK_MAX, (&base), (&limit));
    const uint32_t shown = ((total <= MEM_WALK_MAX) ? total : MEM_WALK_MAX);
    char line[256];
    snprintf(line, sizeof line, "\n[appmem] %lu active allocations\n",
             (unsigned long)total);
    out(line);
    if ((!total)) {
        out("  (none)\n");
        return;
    }
    for (uint32_t i = 0; (i < shown); (i++)) {
        const sgx_mem_block_t *e = (&blks[i]);
        char kb[16];
        fmt_size_kb(e->size, kb, sizeof kb);
        snprintf(line, sizeof line, "  %3lu %s 0x%08lX %8lu (%s)  %s\n",
                 (unsigned long)i, kind_str(e->kind), (unsigned long)e->addr,
                 (unsigned long)e->size, kb, e->name);
        out(line);
    }
    if ((total > MEM_WALK_MAX)) {
        snprintf(line, sizeof line, "  ... (%lu more allocations omitted)\n",
                 (unsigned long)(total - MEM_WALK_MAX));
        out(line);
    }
}

static void print_shell_arena(const sgx_api_t *api, sgx_mem_block_t *blks,
                              uint32_t backlog_lines) {
    uint32_t base = 0, limit = 0;
    const uint32_t total = api->mem_walk(SGX_MEM_ARENA_SHELL, blks,
                                         MEM_WALK_MAX, (&base), (&limit));
    const uint32_t shown = ((total <= MEM_WALK_MAX) ? total : MEM_WALK_MAX);
    char line[256];
    if (((!total) && (!base))) {
        snprintf(line, sizeof line, "\n[sgsh heap] not running (backlog %lu lines)\n",
                 (unsigned long)backlog_lines);
        out(line);
        return;
    }
    uint32_t used_b = 0, free_b = 0, n_used = 0, n_free = 0, largest = 0;
    for (uint32_t i = 0; (i < shown); (i++)) {
        if ((blks[i].kind == SGX_MEM_BLK_USED)) {
            used_b += blks[i].size;
            n_used++;
        } else {
            free_b += blks[i].size;
            n_free++;
            if ((blks[i].size > largest))
                largest = blks[i].size;
        }
    }
    snprintf(line, sizeof line,
             "\n[sgsh heap] 0x%08lX..0x%08lX (%lu B, %lu blocks, backlog %lu lines)\n"
             "  used: %lu B (%lu)  free: %lu B (%lu frags, max %lu B)\n",
             (unsigned long)base, (unsigned long)limit,
             (unsigned long)(limit - base), (unsigned long)total,
             (unsigned long)backlog_lines, (unsigned long)used_b,
             (unsigned long)n_used, (unsigned long)free_b,
             (unsigned long)n_free, (unsigned long)largest);
    out(line);
    for (uint32_t i = 0; (i < shown); (i++)) {
        const sgx_mem_block_t *e = (&blks[i]);
        char kb[16];
        fmt_size_kb(e->size, kb, sizeof kb);
        snprintf(line, sizeof line, "  %3lu %s 0x%08lX..0x%08lX %8lu (%s)\n",
                 (unsigned long)i, kind_str(e->kind), (unsigned long)e->addr,
                 (unsigned long)(e->addr + e->size), (unsigned long)e->size,
                 kb);
        out(line);
    }
    if ((total > shown)) {
        snprintf(line, sizeof line, "  ... (%lu more blocks omitted)\n",
                 (unsigned long)(total - shown));
        out(line);
    }
}

int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    int first = 0;
    if ((((argc > 0) && argv[0]) &&
         (strcmp(argv[0], api->program_path()) == 0)))
        first = 1;

    bool quiet = false;
    bool show_sram = false;
    bool show_psram = false;
    bool show_app = false;
    bool show_shell = false;
    bool any_sel = false;

    for (int i = first; (i < argc); (i++)) {
        const char *a = argv[i];
        if (((strcmp(a, "-h") == 0) || (strcmp(a, "--help") == 0))) {
            out("usage: mem [-q | -s | -p | -a | -g]\n"
                "  (default)  summary + all arena details\n"
                "  -q         summary only\n"
                "  -s         SRAM arena blocks\n"
                "  -p         PSRAM arena blocks\n"
                "  -a         appmem allocations\n"
                "  -g         sgsh shell heap blocks\n");
            return 0;
        }
        if (((strcmp(a, "-q") == 0) || (strcmp(a, "-b") == 0))) {
            quiet = true;
        } else if ((strcmp(a, "-s") == 0)) {
            show_sram = true;
            any_sel = true;
        } else if ((strcmp(a, "-p") == 0)) {
            show_psram = true;
            any_sel = true;
        } else if ((strcmp(a, "-a") == 0)) {
            show_app = true;
            any_sel = true;
        } else if ((strcmp(a, "-g") == 0)) {
            show_shell = true;
            any_sel = true;
        }
    }
    if (((!quiet) && (!any_sel))) {
        show_sram = true;
        show_psram = true;
        show_app = true;
        show_shell = true;
    }

    const bool from_filer =
        ((api->run_context && (api->run_context() == SGX_RUN_FILER)));
    g_cap = NULL;
    g_cap_len = 0;
    if (from_filer)
        g_cap = api->psram_alloc(MEM_CAP_SIZE, 4);

    sgx_mem_info_t m;
    api->mem_info((&m));
    char b[256];

    out("Memory Summary\n");
    if (m.sram_total) {
        const uint32_t used = ((m.sram_total - m.sram_free));
        snprintf(b, sizeof b,
                 "  SRAM   %8lu / %8lu B (%3u%%)  free %8lu (largest %8lu)\n",
                 (unsigned long)used, (unsigned long)m.sram_total,
                 percent(used, m.sram_total), (unsigned long)m.sram_free,
                 (unsigned long)m.sram_largest);
        out(b);
    }
    if (m.psram_total) {
        const uint32_t used = ((m.psram_total - m.psram_free));
        snprintf(b, sizeof b,
                 "  PSRAM  %8lu / %8lu B (%3u%%)  free %8lu (largest %8lu)\n",
                 (unsigned long)used, (unsigned long)m.psram_total,
                 percent(used, m.psram_total), (unsigned long)m.psram_free,
                 (unsigned long)m.psram_largest);
        out(b);
    }
    snprintf(b, sizeof b, "  apps   %lu blocks: SRAM %lu B, PSRAM %lu B\n",
             (unsigned long)m.app_count, (unsigned long)m.app_sram_bytes,
             (unsigned long)m.app_psram_bytes);
    out(b);
    if (m.shell_heap_total) {
        const uint32_t used = ((m.shell_heap_total - m.shell_heap_free));
        snprintf(b, sizeof b,
                 "  sgsh   heap %8lu / %8lu B (%3u%%)  backlog %lu lines\n",
                 (unsigned long)used, (unsigned long)m.shell_heap_total,
                 percent(used, m.shell_heap_total),
                 (unsigned long)m.shell_backlog_lines);
    } else {
        snprintf(b, sizeof b, "  sgsh   not running (backlog %lu lines)\n",
                 (unsigned long)m.shell_backlog_lines);
    }
    out(b);

    if ((quiet || (!api->mem_walk))) {
        if (g_cap) {
            view_filer_pager(api, g_cap, g_cap_len);
            api->psram_free(g_cap);
            g_cap = NULL;
        } else if (from_filer) {
            out("\n-- press any key to return --");
            (void)api->key(true);
        }
        return 0;
    }

    sgx_mem_block_t *blks =
        api->psram_alloc((MEM_WALK_MAX * (uint32_t)sizeof(sgx_mem_block_t)), 4);
    if ((!blks)) {
        out("mem: out of PSRAM for arena walk\n");
        if (g_cap) {
            view_filer_pager(api, g_cap, g_cap_len);
            api->psram_free(g_cap);
            g_cap = NULL;
        } else if (from_filer) {
            out("\n-- press any key to return --");
            (void)api->key(true);
        }
        return 1;
    }
    if (show_sram)
        print_vmem_arena(api, SGX_MEM_ARENA_SRAM, "SRAM arena", blks);
    if (show_psram)
        print_vmem_arena(api, SGX_MEM_ARENA_PSRAM, "PSRAM arena", blks);
    if (show_app)
        print_app_arena(api, blks);
    if (show_shell)
        print_shell_arena(api, blks, m.shell_backlog_lines);
    api->psram_free(blks);
    if (g_cap) {
        view_filer_pager(api, g_cap, g_cap_len);
        api->psram_free(g_cap);
        g_cap = NULL;
    } else if (from_filer) {
        out("\n-- press any key to return --");
        (void)api->key(true);
    }
    return 0;
}
