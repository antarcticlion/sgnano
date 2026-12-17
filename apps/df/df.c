// df: ドライブの使用量・空き容量を表示する
// 2026-12-14（sgnano SGX シェルコマンド、ABI 5.44 drive_stat 使用）
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SGX_HOST_TEST
#include "sgx_api.h"
#endif

#ifdef SGX_HOST_TEST
typedef struct {
    char letter;
    uint8_t type;
    bool ready;
    bool writable;
    uint64_t total_bytes;
    uint64_t free_bytes;
    char fs_name[12];
    char label[40];
} df_stat_t;

static void df_out(const char *s) { fputs(s, stdout); }
static void df_err(const char *s) { fputs(s, stderr); }

static unsigned df_list_drives(char *letters, unsigned max) {
    static const char mock[] = {'A', 'B', 'S'};
    unsigned n = 0;
    for (unsigned i = 0; i < 3 && n < max; i++) letters[n++] = mock[i];
    return n;
}
static bool df_get_stat(char letter, df_stat_t *st) {
    memset(st, 0, sizeof *st);
    if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 'a' + 'A');
    st->letter = letter;
    st->ready = true;
    st->writable = true;
    if (letter == 'A') {
        st->type = 3;
        st->total_bytes = 320ULL * 1024ULL * 1024ULL * 1024ULL;
        st->free_bytes = 160ULL * 1024ULL * 1024ULL * 1024ULL;
        snprintf(st->fs_name, sizeof st->fs_name, "exFAT");
        snprintf(st->label, sizeof st->label, "DATA320");
        return true;
    }
    if (letter == 'B') {
        st->type = 1;
        st->total_bytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;
        st->free_bytes = 1ULL * 1024ULL * 1024ULL * 1024ULL;
        snprintf(st->fs_name, sizeof st->fs_name, "FAT32");
        return true;
    }
    if (letter == 'S') {
        st->type = 1;
        st->total_bytes = 2560ULL * 4096ULL;
        st->free_bytes = 1024ULL * 4096ULL;
        snprintf(st->fs_name, sizeof st->fs_name, "FAT12");
        snprintf(st->label, sizeof st->label, "SYSDISK");
        return true;
    }
    return false;
}
#else
extern const sgx_api_t *sgx;
typedef sgx_drive_stat_t df_stat_t;

static void df_out(const char *s) { sgx->term_write(s, (uint32_t)strlen(s)); }
static void df_err(const char *s) {
    if (sgx->term_write_err) sgx->term_write_err(s, (uint32_t)strlen(s));
    else sgx->term_write(s, (uint32_t)strlen(s));
}
static unsigned df_list_drives(char *letters, unsigned max) {
    sgx_drive_t ds[26];
    unsigned n = sgx->drives(ds, 26);
    unsigned out = 0;
    for (unsigned i = 0; i < n && out < max; i++) {
        letters[out++] = ds[i].letter;
    }
    return out;
}
static bool df_get_stat(char letter, df_stat_t *st) {
    memset(st, 0, sizeof *st);
    if (sgx->size >= offsetof(sgx_api_t, drive_stat) + sizeof(sgx->drive_stat) &&
        sgx->drive_stat) {
        return sgx->drive_stat(letter, st) == 0;
    }
    // 5.43 以前のファーム向けフォールバック（S: のみ容量表示）
    if (letter >= 'a' && letter <= 'z') letter = (char)(letter - 'a' + 'A');
    sgx_drive_t ds[26];
    unsigned n = sgx->drives(ds, 26);
    for (unsigned i = 0; i < n; i++) {
        if (ds[i].letter == letter) {
            st->letter = letter;
            st->type = ds[i].type;
            st->ready = ds[i].ready;
            if (letter == 'S') {
                st->writable = true;
                st->total_bytes = (uint64_t)sgx->sysdisk_clusters() * 4096ULL;
                st->free_bytes = sgx->sysdisk_free_bytes();
                snprintf(st->fs_name, sizeof st->fs_name, "FAT12");
                snprintf(st->label, sizeof st->label, "SYSDISK");
            } else {
                const char *nm = "OTHER";
                if (ds[i].type == 1 || ds[i].type == 2) nm = "FAT";
                else if (ds[i].type == 3) nm = "exFAT";
                else if (ds[i].type == 4) nm = "NTFS";
                else if (ds[i].type == 5) nm = "ISO9660";
                snprintf(st->fs_name, sizeof st->fs_name, "%s", nm);
            }
            return true;
        }
    }
    return false;
}
#endif

static void fmt_human(uint64_t bytes, char *buf, uint32_t cap) {
    static const char *u[] = {"B", "K", "M", "G", "T"};
    uint64_t v = bytes;
    unsigned ui = 0;
    uint64_t rem = 0;
    while (v >= 1024ULL && ui < 4u) {
        rem = v & 1023ULL;
        v >>= 10;
        ui++;
    }
    if (ui == 0u) {
        snprintf(buf, cap, "%lluB", (unsigned long long)v);
    } else if (v < 10ULL) {
        unsigned dec = (unsigned)((rem * 10ULL + 512ULL) / 1024ULL);
        if (dec >= 10u) { v++; dec = 0u; }
        snprintf(buf, cap, "%llu.%u%s", (unsigned long long)v, dec, u[ui]);
    } else {
        snprintf(buf, cap, "%llu%s", (unsigned long long)v, u[ui]);
    }
}

static void fmt_unit(uint64_t bytes, int mode, char *buf, uint32_t cap) {
    if (mode == 'h') {
        fmt_human(bytes, buf, cap);
    } else if (mode == 'm') {
        snprintf(buf, cap, "%llu", (unsigned long long)((bytes + 524288ULL) / 1048576ULL));
    } else {
        snprintf(buf, cap, "%llu", (unsigned long long)((bytes + 512ULL) / 1024ULL));
    }
}

static int run_df(int argc, char **argv) {
    int mode = 'k'; // 'k' = 1K, 'm' = 1M, 'h' = human
    bool show_type = false;
    bool opts_done = false;
    char letters[26];
    unsigned n = 0;
    bool had_pos = false;
    int rc = 0;

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!opts_done && a[0] == '-' && a[1] != '\0') {
            if (strcmp(a, "--") == 0) {
                opts_done = true;
                continue;
            }
            for (const char *o = a + 1; *o; o++) {
                if (*o == 'h') mode = 'h';
                else if (*o == 'k') mode = 'k';
                else if (*o == 'm') mode = 'm';
                else if (*o == 'T') show_type = true;
                else {
                    df_err("usage: df [-h|-k|-m] [-T] [drive|path...]\n");
                    return 1;
                }
            }
            continue;
        }
        had_pos = true;
        char c = a[0];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        if (c >= 'A' && c <= 'Z' && (a[1] == '\0' || a[1] == ':')) {
            if (n < 26) letters[n++] = c;
        } else {
            df_err("df: specify drive like A:/ or S:\n");
            rc = 1;
        }
    }
    if (!had_pos) {
        n = df_list_drives(letters, 26);
    }

    const char *sz_hdr = (mode == 'h') ? "Size" : ((mode == 'm') ? "1M-blocks" : "1K-blocks");
    char line[160];
    if (show_type) {
        snprintf(line, sizeof line, "%-5s %-8s %10s %10s %10s %5s %s\n",
                 "Drive", "Type", sz_hdr, "Used", "Avail", "Use%", "Label");
    } else {
        snprintf(line, sizeof line, "%-5s %10s %10s %10s %5s %s\n",
                 "Drive", sz_hdr, "Used", "Avail", "Use%", "Label");
    }
    df_out(line);

    for (unsigned k = 0; k < n; k++) {
        df_stat_t st;
        if (!df_get_stat(letters[k], &st)) {
            char eb[64];
            snprintf(eb, sizeof eb, "df: %c: not available\n", letters[k]);
            df_err(eb);
            rc = 1;
            continue;
        }
        char drv[6];
        snprintf(drv, sizeof drv, "%c:/", st.letter);
        if (!st.ready) {
            if (show_type) {
                snprintf(line, sizeof line, "%-5s %-8s %10s %10s %10s %5s %s\n",
                         drv, "-", "-", "-", "-", "-", "(not ready)");
            } else {
                snprintf(line, sizeof line, "%-5s %10s %10s %10s %5s %s\n",
                         drv, "-", "-", "-", "-", "(not ready)");
            }
            df_out(line);
            continue;
        }
        uint64_t used = (st.total_bytes >= st.free_bytes) ? (st.total_bytes - st.free_bytes) : 0ULL;
        char s_tot[20], s_used[20], s_avail[20], s_pct[12];
        if (st.total_bytes > 0ULL) {
            fmt_unit(st.total_bytes, mode, s_tot, sizeof s_tot);
            fmt_unit(used, mode, s_used, sizeof s_used);
            fmt_unit(st.free_bytes, mode, s_avail, sizeof s_avail);
            unsigned pct = (unsigned)((used * 100ULL + (st.total_bytes / 2ULL)) / st.total_bytes);
            if (pct > 100u) pct = 100u;
            snprintf(s_pct, sizeof s_pct, "%u%%", pct);
        } else {
            snprintf(s_tot, sizeof s_tot, "-");
            snprintf(s_used, sizeof s_used, "-");
            snprintf(s_avail, sizeof s_avail, "-");
            snprintf(s_pct, sizeof s_pct, "-");
        }
        const char *fs = st.fs_name[0] ? st.fs_name : "-";
        const char *lb = st.label[0] ? st.label : (st.writable ? "" : "(ro)");
        if (show_type) {
            snprintf(line, sizeof line, "%-5s %-8s %10s %10s %10s %5s %s\n",
                     drv, fs, s_tot, s_used, s_avail, s_pct, lb);
        } else {
            snprintf(line, sizeof line, "%-5s %10s %10s %10s %5s %s\n",
                     drv, s_tot, s_used, s_avail, s_pct, lb);
        }
        df_out(line);
    }
    return rc;
}

#ifdef SGX_HOST_TEST
int main(int argc, char **argv) { return run_df(argc, argv); }
#else
int sgx_main(const sgx_api_t *api, int argc, char **argv) {
    (void)api;
    return run_df(argc, argv);
}
#endif
