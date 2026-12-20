// m68krun.c — comrun の 68000 実行部（2026-12-15）
//
// 1MB（0x000000..0x0FFFFF）のメモリ模型を 1 つ持ち、次の形式を同じ
// cpu68000 の上で動かす。
//   - sgcc --target=68000 のフラットイメージ（0x0000 の固定ベクタ表、
//     TRAP #15 は D0=0 終了 / D0=1 文字出力）
//   - OS-9/68K のプログラムモジュール（4AFC、ヘッダのパリティと CRC、
//     データ領域と初期化表・参照表、TRAP #0 のシステムコール）
//   - CP/M-68K の .68K（601A/601B の頭、ベースページ 0x400、TRAP #2 BDOS・
//     TRAP #3 BIOS）
//   - Human68k の .X（4855 のヘッダと再配置表、F ライン $FFxx の DOS 呼び出し、
//     TRAP #15 の IOCS 呼び出し）
// スーパーバイザー用のスタブは 0x0FF000 以降に置き、スタックは 0x0FF800 から
// 下へ伸びる。X のプログラムは 0x010000 に読む。
#include "m68krun.h"
#include "cpu68000.h"
#include "gfxbridge.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define M68K_MEM_SIZE 0x00100000u
#define M68K_STACK_TOP 0x000FF000u
#define M68K_SV_STACK_TOP 0x000FF800u
#define M68K_STUB_BASE 0x000FF000u
#define M68K_STUB_SLOTS 80u
#define M68K_STUB_SGCC 0u
#define M68K_STUB_OS9 1u
#define M68K_STUB_CPM_BDOS 2u
#define M68K_STUB_CPM_BIOS 3u
#define M68K_STUB_HUMAN_DOS 4u
#define M68K_STUB_HUMAN_IOCS 5u
#define M68K_STUB_CPM_RET 6u
#define M68K_STUB_EXC0 8u
#define M68K_STUB_EXC(vec) (M68K_STUB_EXC0 + (vec))

// OS-9/68K のシステムコール番号（oskdefs.d / os9funcs.h と同じ）
enum {
    OS9_F_EXIT = 0x06,
    OS9_F_MEM = 0x07,
    OS9_F_SLEEP = 0x0A,
    OS9_F_ID = 0x0C,
    OS9_F_PERR = 0x0F,
    OS9_F_TIME = 0x15,
    OS9_F_SRQMEM = 0x28,
    OS9_F_SRTMEM = 0x29,
    OS9_I_DUP = 0x82,
    OS9_I_CREATE = 0x83,
    OS9_I_OPEN = 0x84,
    OS9_I_DELETE = 0x87,
    OS9_I_SEEK = 0x88,
    OS9_I_READ = 0x89,
    OS9_I_WRITE = 0x8A,
    OS9_I_READLN = 0x8B,
    OS9_I_WRITELN = 0x8C,
    OS9_I_GETSTT = 0x8D,
    OS9_I_SETSTT = 0x8E,
    OS9_I_CLOSE = 0x8F
};
enum {
    OS9_E_PTHFUL = 200,
    OS9_E_BPNUM = 201,
    OS9_E_BMODE = 203,
    OS9_E_UNKSVC = 208,
    OS9_E_MEMFUL = 207,
    OS9_E_EOF = 211,
    OS9_E_FNA = 214,
    OS9_E_PNNF = 216,
    OS9_E_CEF = 218,
    OS9_E_READ = 244,
    OS9_E_FULL = 248
};

typedef enum {
    FMT_SGCC = 0,
    FMT_OS9,
    FMT_CPM68K,
    FMT_HUMAN68K
} m68k_fmt_t;

typedef struct {
    m68k_fmt_t fmt;
    bool exited;
    bool bad;
    int exit_code;
    uint32_t data_base, data_total;
    uint32_t human_psp;
    uint32_t heap_next, heap_end;
    bool os9_open[32];
    uint8_t os9_file[32]; // ファイルの番号 + 1（0 = 標準の口）
    uint32_t cpm_dma;
    char bad_msg[192];
} m68k_state_t;

typedef struct {
    uint32_t entry, ssp, usp;
    bool user_mode, is_sgcc;
    uint32_t d[8], a[7];
} m68k_cfg_t;

static uint8_t g_m68k_mem[M68K_MEM_SIZE];

// ---- メモリ（ビッグエンディアン、24 ビット番地）----
static uint8_t m68k_rd8(uint32_t a) {
    a &= 0x00FFFFFFu;
    return a < M68K_MEM_SIZE ? g_m68k_mem[a] : 0u;
}
static void m68k_wr8(uint32_t a, uint8_t v) {
    a &= 0x00FFFFFFu;
    if (a < M68K_MEM_SIZE) g_m68k_mem[a] = v;
}
static uint16_t m68k_rd16(uint32_t a) {
    return (uint16_t)(((uint16_t)m68k_rd8(a) << 8) | m68k_rd8(a + 1u));
}
static void m68k_wr16(uint32_t a, uint16_t v) {
    m68k_wr8(a, (uint8_t)(v >> 8));
    m68k_wr8(a + 1u, (uint8_t)v);
}
static uint32_t m68k_rd32(uint32_t a) {
    return ((uint32_t)m68k_rd16(a) << 16) | m68k_rd16(a + 2u);
}
static void m68k_wr32(uint32_t a, uint32_t v) {
    m68k_wr16(a, (uint16_t)(v >> 16));
    m68k_wr16(a + 2u, (uint16_t)v);
}
static uint8_t m68k_rd_cb(void *ctx, uint32_t a) {
    (void)ctx;
    return m68k_rd8(a);
}
static void m68k_wr_cb(void *ctx, uint32_t a, uint8_t v) {
    (void)ctx;
    m68k_wr8(a, v);
}
static uint16_t m68k_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static uint32_t m68k_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static uint32_t m68k_align16(uint32_t v) { return (v + 15u) & ~15u; }

// ゲストの番地からホストのバイト列への指し方。範囲を越えれば NULL
static uint8_t *m68k_guest_ptr(uint32_t a, uint32_t n) {
    a &= 0x00FFFFFFu;
    if (a >= M68K_MEM_SIZE || n > M68K_MEM_SIZE - a) return NULL;
    return g_m68k_mem + a;
}
// パス: NUL まで（os9 なら空白・CR まで）。\ は / に直す。戻り: 読んだ長さ
static uint32_t m68k_guest_path(uint32_t a, char *out, uint32_t cap, bool os9) {
    uint32_t n = 0u;
    while (n + 1u < cap) {
        const uint8_t ch = m68k_rd8(a + n);
        if (ch == 0u || (os9 && ch <= 0x20u)) break;
        out[n++] = (ch == '\\') ? '/' : (char)ch;
    }
    out[n] = '\0';
    return n;
}

// ---- 例外のスタブ（RTE を置き、実行の前に割り込みを処理する）----
static uint32_t m68k_stub_addr(unsigned slot) {
    return M68K_STUB_BASE + (uint32_t)slot * 4u;
}
static void m68k_mem_reset(void) {
    memset(g_m68k_mem, 0, sizeof g_m68k_mem);
    for (unsigned i = 0u; i < M68K_STUB_SLOTS; i++) {
        const uint32_t a = m68k_stub_addr(i);
        m68k_wr16(a, 0x4E73u); // RTE
        m68k_wr16(a + 2u, 0x4E71u);
    }
}
static void m68k_set_vector(unsigned vec, unsigned slot) {
    m68k_wr32((uint32_t)vec * 4u, m68k_stub_addr(slot));
}
static void m68k_setup_vectors(uint32_t entry, bool keep_reset) {
    if (!keep_reset) {
        m68k_wr32(0u, M68K_SV_STACK_TOP);
        m68k_wr32(4u, entry);
    }
    for (unsigned v = 2u; v < 64u; v++)
        m68k_set_vector(v, M68K_STUB_EXC(v));
}
static uint32_t m68k_frame_sp(const cpu68000_t *c) {
    return (c->sr & CPU68000_SR_S) ? c->ssp : c->usp;
}
static uint32_t m68k_frame_pc(const cpu68000_t *c) {
    return m68k_rd32(m68k_frame_sp(c) + 2u);
}
static void m68k_frame_set_pc(const cpu68000_t *c, uint32_t pc) {
    m68k_wr32(m68k_frame_sp(c) + 2u, pc);
}

// ---- エラーの記録 ----
static void m68k_badf(m68k_state_t *st, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
static void m68k_badf(m68k_state_t *st, const char *fmt, ...) {
    if (st->bad) return;
    st->bad = true;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(st->bad_msg, sizeof st->bad_msg, fmt, ap);
    va_end(ap);
}

// ---- 小道具 ----
static uint8_t m68k_upper(uint8_t c) {
    if (c >= 'a' && c <= 'z') return (uint8_t)(c - 'a' + 'A');
    return c;
}
static unsigned m68k_write_cstr(uint32_t addr, const char *s) {
    unsigned n = 0u;
    if (!s) return 0u;
    while (s[n]) {
        m68k_wr8(addr + n, (uint8_t)s[n]);
        n++;
    }
    m68k_wr8(addr + n, 0u);
    return n;
}
static void m68k_out_cstr(const comrun_io_t *io, uint32_t addr, bool to_err) {
    for (unsigned i = 0u; i < 65536u; i++) {
        const uint8_t ch = m68k_rd8(addr + i);
        if (ch == 0u) break;
        if (to_err) io->err_bytes((const char *)&ch, 1u);
        else io->out_ch((int)ch);
    }
}
static void m68k_time_of_day(const comrun_io_t *io, unsigned *hh,
                             unsigned *mm, unsigned *ss) {
    const uint64_t ms = io->ms ? (uint64_t)io->ms() : 0u;
    const unsigned t = (unsigned)((ms / 1000u) % 86400u);
    *hh = t / 3600u;
    *mm = (t / 60u) % 60u;
    *ss = t % 60u;
}
static unsigned m68k_bcd(unsigned v) {
    return ((v / 10u) % 10u) << 4 | (v % 10u);
}

// ---- OS-9 の CRC（24 ビット、多項式 0x800063）----
static uint32_t m68k_os9_crc(const uint8_t *p, uint32_t n) {
    uint32_t crc = 0x00FFFFFFu;
    for (uint32_t i = 0u; i < n; i++) {
        crc ^= (uint32_t)p[i] << 16;
        for (int b = 0; b < 8; b++) {
            if (crc & 0x00800000u)
                crc = ((crc << 1) ^ 0x00800063u) & 0x00FFFFFFu;
            else
                crc = (crc << 1) & 0x00FFFFFFu;
        }
    }
    return crc;
}

// ============================================================
// ローダー
// ============================================================
static bool m68k_is_sgcc(const uint8_t *f, uint32_t n) {
    if (n < 0x100u) return false;
    const uint32_t ssp = m68k_be32(f);
    const uint32_t pc = m68k_be32(f + 4u);
    const uint32_t trap = m68k_be32(f + 0xBCu);
    if ((ssp & 1u) || (pc & 1u) || (trap & 1u)) return false;
    if (ssp < 0x100u || ssp > M68K_MEM_SIZE) return false;
    if (pc < 0x100u || pc >= n || pc >= ssp) return false;
    if (trap < 0x100u || trap >= n || trap >= ssp) return false;
    return true;
}
#define M68K_FLAT_ARG_ADDR 0x000FFE00u

static bool m68k_load_sgcc(const uint8_t *f, uint32_t n, int argc, char **argv,
                           m68k_cfg_t *cfg, const char **why, m68k_state_t *st) {
    if (n > M68K_STACK_TOP) {
        *why = "sgcc 68000 image is too large (over 0xFF000)";
        return false;
    }
    memcpy(g_m68k_mem, f, n);
    // フラット画像のコマンド行はスタックの上の空きに NUL 終端で置き、A5 で渡す
    unsigned clen = 0u;
    for (int i = 0; i < argc && clen < 250u; i++) {
        if (!argv[i]) continue;
        if (clen > 0u && clen < 250u) g_m68k_mem[M68K_FLAT_ARG_ADDR + clen++] = ' ';
        for (const char *p = argv[i]; *p && clen < 250u; p++)
            g_m68k_mem[M68K_FLAT_ARG_ADDR + clen++] = (uint8_t)*p;
    }
    g_m68k_mem[M68K_FLAT_ARG_ADDR + clen] = 0u;
    cfg->is_sgcc = true;
    cfg->user_mode = false;
    cfg->a[5] = M68K_FLAT_ARG_ADDR;
    m68k_setup_vectors(0u, true);
    m68k_set_vector(47u, M68K_STUB_SGCC);
    st->fmt = FMT_SGCC;
    return true;
}

static bool m68k_load_os9(const uint8_t *f, uint32_t n, int argc, char **argv,
                          m68k_cfg_t *cfg, const char **why,
                          m68k_state_t *st) {
    if (n < 0x48u || m68k_be16(f) != 0x4AFCu) {
        *why = "not an OS-9 module";
        return false;
    }
    if (f[0x12] != 1u || f[0x13] != 1u) {
        *why = "OS-9 module is not a 68000 program";
        return false;
    }
    const uint32_t msize = m68k_be32(f + 4u);
    if (msize < 0x48u || msize > n) {
        *why = "OS-9 module size is out of range";
        return false;
    }
    uint16_t px = 0u;
    for (uint32_t i = 0u; i < 0x30u; i += 2u) px ^= m68k_be16(f + i);
    if (px != 0xFFFFu) {
        *why = "OS-9 module header parity is bad";
        return false;
    }
    if (m68k_os9_crc(f, msize) != 0x00800FE3u) {
        *why = "OS-9 module CRC is bad";
        return false;
    }
    const uint32_t mexec = m68k_be32(f + 0x30u);
    const uint32_t mdata = m68k_be32(f + 0x38u);
    const uint32_t mstack = m68k_be32(f + 0x3Cu);
    const uint32_t midata = m68k_be32(f + 0x40u);
    const uint32_t midref = m68k_be32(f + 0x44u);
    if (mexec >= msize || (mexec & 1u) || mdata > 0x00080000u ||
        mstack > 0x00080000u) {
        *why = "OS-9 module entry or data size is bad";
        return false;
    }
    char params[260];
    unsigned plen = 0u;
    for (int i = 0; i < argc; i++) {
        if (!argv[i]) continue;
        if (plen > 0u && plen < sizeof params - 2u) params[plen++] = ' ';
        for (const char *p = argv[i]; *p && plen < sizeof params - 2u; p++)
            params[plen++] = *p;
    }
    const uint32_t param_size = (plen > 0u) ? (plen + 1u) : 0u;
    const uint32_t mod_base = 0x00000400u;
    const uint32_t data_base = m68k_align16(mod_base + msize);
    const uint32_t total = m68k_align16(mdata + mstack + param_size);
    if (total < mdata || total < mstack ||
        (uint64_t)data_base + total > M68K_STACK_TOP) {
        *why = "OS-9 program does not fit in 1 MB";
        return false;
    }
    memcpy(g_m68k_mem + mod_base, f, msize);
    memset(g_m68k_mem + data_base, 0, total);
    if (midata != 0u) {
        if ((uint64_t)midata + 8u > msize) {
            *why = "OS-9 initialized-data table is out of range";
            return false;
        }
        const uint32_t doff = m68k_be32(f + midata);
        const uint32_t cnt = m68k_be32(f + midata + 4u);
        if ((uint64_t)midata + 8u + cnt > msize ||
            (uint64_t)doff + cnt > mdata) {
            *why = "OS-9 initialized-data table is bad";
            return false;
        }
        if (cnt) memcpy(g_m68k_mem + data_base + doff, f + midata + 8u, cnt);
    }
    if (midref != 0u) {
        if (midref >= msize) {
            *why = "OS-9 pointer-reference table is out of range";
            return false;
        }
        uint32_t ir = mod_base + midref;
        const uint32_t ir_end = mod_base + msize;
        for (int table = 0; table < 2; table++) {
            for (;;) {
                if (ir + 4u > ir_end) {
                    *why = "OS-9 pointer-reference table is unterminated";
                    return false;
                }
                const uint16_t hi = m68k_rd16(ir);
                const uint16_t cnt = m68k_rd16(ir + 2u);
                ir += 4u;
                if (cnt == 0u) break;
                for (unsigned i = 0u; i < cnt; i++) {
                    if (ir + 2u > ir_end) {
                        *why = "OS-9 pointer-reference table is truncated";
                        return false;
                    }
                    const uint16_t lo = m68k_rd16(ir);
                    ir += 2u;
                    const uint32_t poff = ((uint32_t)hi << 16) | lo;
                    if ((uint64_t)poff + 4u > mdata) {
                        *why = "OS-9 pointer-reference entry is out of range";
                        return false;
                    }
                    const uint32_t pa = data_base + poff;
                    const uint32_t add = (table == 0) ? mod_base : data_base;
                    m68k_wr32(pa, m68k_rd32(pa) + add);
                }
            }
        }
    }
    const uint32_t argp = data_base + total - param_size;
    if (param_size > 0u) {
        memcpy(g_m68k_mem + argp, params, plen);
        g_m68k_mem[argp + plen] = 0u;
    } else if (argp < M68K_MEM_SIZE) {
        g_m68k_mem[argp] = 0u;
    }
    cfg->is_sgcc = false;
    cfg->user_mode = true;
    cfg->entry = mod_base + mexec;
    cfg->ssp = M68K_SV_STACK_TOP;
    cfg->usp = argp;
    cfg->a[1] = data_base + total;
    cfg->a[3] = mod_base;
    cfg->a[5] = argp;
    cfg->a[6] = data_base + 0x8000u;
    cfg->d[0] = 1u;
    cfg->d[2] = 128u;
    cfg->d[3] = 3u;
    cfg->d[5] = param_size;
    cfg->d[6] = total;
    st->data_base = data_base;
    st->data_total = total;
    st->heap_next = m68k_align16(data_base + total);
    st->heap_end = M68K_STACK_TOP;
    if (st->heap_next > st->heap_end) st->heap_next = st->heap_end;
    st->os9_open[0] = st->os9_open[1] = st->os9_open[2] = true;
    m68k_setup_vectors(cfg->entry, false);
    m68k_set_vector(32u, M68K_STUB_OS9);
    st->fmt = FMT_OS9;
    return true;
}

static void m68k_cpm_fcb(uint32_t addr, const char *arg) {
    for (unsigned i = 0u; i < 36u; i++) m68k_wr8(addr + i, 0u);
    if (!arg || !*arg) return;
    const char *p = arg;
    uint8_t drive = 0u;
    if (p[0] && p[1] == ':') {
        const uint8_t c = m68k_upper((uint8_t)p[0]);
        if (c >= 'A' && c <= 'Z') drive = (uint8_t)(c - 'A' + 1u);
        p += 2;
    }
    m68k_wr8(addr, drive);
    unsigned k = 0u;
    while (*p && *p != '.' && *p != '/' && *p != '\\' && k < 8u) {
        const uint8_t c = m68k_upper((uint8_t)*p++);
        if (c >= 32u && c < 127u) {
            m68k_wr8(addr + 1u + k, c);
            k++;
        }
    }
    while (k < 8u) {
        m68k_wr8(addr + 1u + k, ' ');
        k++;
    }
    if (*p == '.') p++;
    k = 0u;
    while (*p && *p != '/' && *p != '\\' && k < 3u) {
        const uint8_t c = m68k_upper((uint8_t)*p++);
        if (c >= 32u && c < 127u) {
            m68k_wr8(addr + 9u + k, c);
            k++;
        }
    }
    while (k < 3u) {
        m68k_wr8(addr + 9u + k, ' ');
        k++;
    }
}

static bool m68k_load_cpm(const uint8_t *f, uint32_t n, int argc, char **argv,
                          m68k_cfg_t *cfg, const char **why,
                          m68k_state_t *st) {
    if (n < 28u) {
        *why = "not a CP/M-68K program";
        return false;
    }
    const uint16_t magic = m68k_be16(f);
    if (magic != 0x601Au && magic != 0x601Bu) {
        *why = "not a CP/M-68K program";
        return false;
    }
    const uint32_t hdr_size = (magic == 0x601Au) ? 28u : 36u;
    if (n < hdr_size) {
        *why = "CP/M-68K header is truncated";
        return false;
    }
    const uint32_t text_len = m68k_be32(f + 2u);
    const uint32_t data_len = m68k_be32(f + 6u);
    const uint32_t bss_len = m68k_be32(f + 10u);
    const uint32_t sym_len = m68k_be32(f + 14u);
    const uint32_t text_linked = m68k_be32(f + 22u);
    const uint16_t reloc_flag = m68k_be16(f + 26u);
    const uint32_t data_linked =
        (magic == 0x601Au) ? (text_linked + text_len) : m68k_be32(f + 28u);
    const uint32_t bss_linked =
        (magic == 0x601Au) ? (data_linked + data_len) : m68k_be32(f + 32u);
    if (text_len == 0u || (text_len & 1u) || (data_len & 1u) ||
        text_len > 0x200000u || data_len > 0x200000u ||
        bss_len > 0x200000u || sym_len > 0x200000u) {
        *why = "CP/M-68K header sizes are bad";
        return false;
    }
    const uint64_t end_data = (uint64_t)hdr_size + text_len + data_len;
    const uint64_t end_sym = end_data + sym_len;
    if (end_sym > n) {
        *why = "CP/M-68K file is truncated";
        return false;
    }
    const uint32_t rpos = (uint32_t)end_sym;
    const uint32_t nwords = (text_len + data_len) / 2u;
    if (reloc_flag == 0u && (uint64_t)rpos + (uint64_t)nwords * 2u > n) {
        *why = "CP/M-68K relocation table is truncated";
        return false;
    }
    uint32_t load_text = (text_linked == 0u) ? 0x500u : text_linked;
    if (load_text < 0x500u) load_text = 0x500u;
    if (load_text > 0x000FF000u || text_len > 0xFF000u - load_text) {
        *why = "CP/M-68K text does not fit";
        return false;
    }
    const uint32_t bias_text = load_text - text_linked;
    if ((uint64_t)data_linked + bias_text > 0xFFFFFFFFu ||
        (uint64_t)bss_linked + bias_text > 0xFFFFFFFFu) {
        *why = "CP/M-68K relocation bias is bad";
        return false;
    }
    const uint32_t load_data = data_linked + bias_text;
    const uint32_t load_bss = bss_linked + bias_text;
    const uint32_t bias_data = load_data - data_linked;
    const uint32_t bias_bss = load_bss - bss_linked;
    if (load_data < 0x500u || load_bss < 0x500u ||
        load_data > 0x000FF000u || data_len > 0xFF000u - load_data ||
        load_bss > 0x000FF000u || bss_len > 0xFF000u - load_bss) {
        *why = "CP/M-68K data does not fit";
        return false;
    }
    if ((load_data < load_text + text_len &&
         load_text < load_data + data_len) ||
        (load_bss < load_text + text_len &&
         load_text < load_bss + bss_len) ||
        (load_bss < load_data + data_len &&
         load_data < load_bss + bss_len)) {
        *why = "CP/M-68K segments overlap";
        return false;
    }
    memcpy(g_m68k_mem + load_text, f + hdr_size, text_len);
    if (data_len) memcpy(g_m68k_mem + load_data, f + hdr_size + text_len, data_len);
    if (bss_len) memset(g_m68k_mem + load_bss, 0, bss_len);
    if (reloc_flag == 0u) {
        const uint32_t text_words = text_len / 2u;
        for (uint32_t i = 0u; i < nwords; i++) {
            const uint16_t rw = m68k_be16(f + rpos + i * 2u);
            const unsigned typ = (unsigned)(rw & 7u);
            const uint32_t waddr = (i < text_words)
                                       ? load_text + i * 2u
                                       : load_data + (i - text_words) * 2u;
            if (typ == 5u) {
                if (i + 1u >= nwords) {
                    *why = "CP/M-68K relocation pair is truncated";
                    return false;
                }
                const uint16_t rw2 = m68k_be16(f + rpos + (i + 1u) * 2u);
                const unsigned t2 = (unsigned)(rw2 & 7u);
                uint32_t add = 0u;
                if (t2 == 1u) add = bias_data;
                else if (t2 == 2u) add = bias_text;
                else if (t2 == 3u) add = bias_bss;
                else if (t2 == 4u) {
                    *why = "CP/M-68K relocation has an undefined symbol";
                    return false;
                }
                if (add) m68k_wr32(waddr, m68k_rd32(waddr) + add);
                i++;
            } else if (typ == 1u) {
                if (bias_data)
                    m68k_wr16(waddr, (uint16_t)(m68k_rd16(waddr) + bias_data));
            } else if (typ == 2u) {
                if (bias_text)
                    m68k_wr16(waddr, (uint16_t)(m68k_rd16(waddr) + bias_text));
            } else if (typ == 3u) {
                if (bias_bss)
                    m68k_wr16(waddr, (uint16_t)(m68k_rd16(waddr) + bias_bss));
            } else if (typ == 4u) {
                *why = "CP/M-68K relocation has an undefined symbol";
                return false;
            }
        }
    }
    // ベースページ（0x400）と最初のスタック
    memset(g_m68k_mem + 0x400u, 0, 0x100u);
    m68k_wr32(0x400u, 0x400u);
    m68k_wr32(0x404u, M68K_STACK_TOP);
    m68k_wr32(0x408u, load_text);
    m68k_wr32(0x40Cu, text_len);
    m68k_wr32(0x410u, load_data);
    m68k_wr32(0x414u, data_len);
    m68k_wr32(0x418u, load_bss);
    m68k_wr32(0x41Cu, bss_len);
    const uint32_t bend = load_bss + bss_len;
    m68k_wr32(0x420u, bend < M68K_STACK_TOP ? M68K_STACK_TOP - bend : 0u);
    if (argc > 0 && argv[0]) m68k_cpm_fcb(0x45Cu, argv[0]);
    if (argc > 1 && argv[1]) m68k_cpm_fcb(0x438u, argv[1]);
    char tail[128];
    unsigned tlen = 0u;
    for (int i = 0; i < argc && tlen < 126u; i++) {
        if (!argv[i]) continue;
        if (i > 0 && tlen < 126u) tail[tlen++] = ' ';
        for (const char *p = argv[i]; *p && tlen < 126u; p++)
            tail[tlen++] = *p;
    }
    m68k_wr8(0x480u, (uint8_t)tlen);
    for (unsigned i = 0u; i < tlen; i++) m68k_wr8(0x481u + i, (uint8_t)tail[i]);
    m68k_wr8(0x481u + tlen, 0u);
    cfg->a[5] = 0x481u;
    uint32_t sp = M68K_STACK_TOP;
    sp -= 4u;
    m68k_wr32(sp, 0x400u);
    sp -= 4u;
    m68k_wr32(sp, m68k_stub_addr(M68K_STUB_CPM_RET));
    cfg->is_sgcc = false;
    cfg->user_mode = true;
    cfg->entry = load_text;
    cfg->ssp = M68K_SV_STACK_TOP;
    cfg->usp = sp;
    st->fmt = FMT_CPM68K;
    st->cpm_dma = 0x480u;
    m68k_setup_vectors(cfg->entry, false);
    m68k_set_vector(34u, M68K_STUB_CPM_BDOS);
    m68k_set_vector(35u, M68K_STUB_CPM_BIOS);
    return true;
}

static bool m68k_load_human(const uint8_t *f, uint32_t n, int argc,
                            char **argv, m68k_cfg_t *cfg, const char **why,
                            m68k_state_t *st) {
    if (n < 0x40u || m68k_be16(f) != 0x4855u) {
        *why = "not a Human68k .X file";
        return false;
    }
    if (f[3] > 2u) {
        *why = "Human68k .X load mode is bad";
        return false;
    }
    if (m68k_be32(f + 0x3Cu) != 0u) {
        *why = "BIND-ed Human68k .X is not supported";
        return false;
    }
    const uint32_t base_linked = m68k_be32(f + 4u);
    const uint32_t entry_linked = m68k_be32(f + 8u);
    const uint32_t text_len = m68k_be32(f + 0x0Cu);
    const uint32_t data_len = m68k_be32(f + 0x10u);
    const uint32_t bss_len = m68k_be32(f + 0x14u);
    const uint32_t reloc_len = m68k_be32(f + 0x18u);
    if (text_len == 0u || (text_len & 1u) || (data_len & 1u) ||
        text_len > 0x00080000u || data_len > 0x00080000u ||
        bss_len > 0x00080000u || reloc_len > 0x00020000u) {
        *why = "Human68k .X header sizes are bad";
        return false;
    }
    const uint64_t text_file_end = (uint64_t)0x40u + text_len + data_len;
    if (text_file_end + reloc_len > n) {
        *why = "Human68k .X file is truncated";
        return false;
    }
    uint32_t load_base, delta;
    if (base_linked == 0u) {
        load_base = 0x00010000u;
        delta = load_base;
    } else {
        load_base = base_linked;
        delta = 0u;
    }
    if (load_base < 0x8000u) {
        *why = "Human68k .X base address is too low";
        return false;
    }
    const uint32_t text_data = text_len + data_len;
    if ((uint64_t)load_base + text_data + bss_len > 0x000E0000u) {
        *why = "Human68k .X program does not fit in 1 MB";
        return false;
    }
    const uint32_t entry = load_base + entry_linked;
    if (entry_linked < base_linked ||
        entry < load_base ||
        entry >= load_base + text_data ||
        (entry & 1u)) {
        *why = "Human68k .X entry point is out of range";
        return false;
    }
    memcpy(g_m68k_mem + load_base, f + 0x40u, text_len);
    if (data_len)
        memcpy(g_m68k_mem + load_base + text_len, f + 0x40u + text_len,
               data_len);
    if (bss_len) memset(g_m68k_mem + load_base + text_data, 0, bss_len);
    // 再配置表（差分の語。奇数 = 語、偶数 = 長語、1 = 次の長語が差分）
    const uint32_t rp_end = 0x40u + text_data + reloc_len;
    uint32_t rp = 0x40u + text_data;
    uint32_t off = 0u;
    while (rp < rp_end) {
        if (rp + 2u > rp_end) {
            *why = "Human68k .X relocation table is truncated";
            return false;
        }
        uint32_t d16 = m68k_be16(f + rp);
        rp += 2u;
        if (d16 == 0u && rp == rp_end && off != 0u) break;
        if (d16 == 1u) {
            if (rp + 4u > rp_end) {
                *why = "Human68k .X relocation table is truncated";
                return false;
            }
            d16 = m68k_be32(f + rp);
            rp += 4u;
        }
        if (d16 & 1u) {
            const uint32_t disp = d16 & ~1u;
            if ((uint64_t)off + disp + 2u > text_data) {
                *why = "Human68k .X word relocation is out of range";
                return false;
            }
            off += disp;
            const uint32_t a = load_base + off;
            m68k_wr16(a, (uint16_t)(m68k_rd16(a) + delta));
        } else {
            if ((uint64_t)off + d16 + 4u > text_data) {
                *why = "Human68k .X longword relocation is out of range";
                return false;
            }
            off += d16;
            const uint32_t a = load_base + off;
            m68k_wr32(a, m68k_rd32(a) + delta);
        }
    }
    const uint32_t end_prog = load_base + text_data + bss_len;
    const uint32_t psp = load_base - 0x100u;
    const uint32_t env_addr = 0x00004000u;
    const uint32_t cmd_addr = 0x00006000u;
    // 環境とコマンド行
    memset(g_m68k_mem + env_addr, 0, 0x400u);
    m68k_wr32(env_addr, 256u);
    m68k_write_cstr(env_addr + 4u, "path=A:\\");
    m68k_write_cstr(env_addr + 4u + 9u, "COMSPEC=A:\\COMMAND.X");
    char cmd[256];
    unsigned clen = 0u;
    for (int i = 0; i < argc; i++) {
        if (!argv[i]) continue;
        if (i > 0 && clen < 253u) cmd[clen++] = ' ';
        for (const char *p = argv[i]; *p && clen < 253u; p++) cmd[clen++] = *p;
    }
    m68k_wr8(cmd_addr, (uint8_t)clen);
    for (unsigned i = 0u; i < clen; i++)
        m68k_wr8(cmd_addr + 1u + i, (uint8_t)cmd[i]);
    m68k_wr8(cmd_addr + 1u + clen, 0u);
    cfg->a[5] = cmd_addr + 1u;
    // PSP（メモリブロック 16 バイト＋PSP 256 バイトのうち先頭から 0x100）
    memset(g_m68k_mem + psp, 0, 0x100u);
    m68k_wr32(psp + 8u, end_prog);
    m68k_wr32(psp + 0x10u, env_addr);
    m68k_wr32(psp + 0x20u, cmd_addr);
    m68k_wr32(psp + 0x30u, load_base + text_data);
    m68k_wr32(psp + 0x34u, load_base + text_data);
    m68k_wr32(psp + 0x38u, end_prog);
    m68k_write_cstr(psp + 0x80u, "A:\\PROG.X");
    m68k_write_cstr(psp + 0xC4u, "PROG.X");
    st->human_psp = psp;
    uint32_t heap_start = m68k_align16(end_prog);
    if (heap_start + 0x1000u > 0x000E0000u) heap_start = 0x000E0000u;
    st->heap_next = heap_start;
    st->heap_end = 0x000E0000u;
    cfg->is_sgcc = false;
    cfg->user_mode = true;
    cfg->entry = entry;
    cfg->ssp = M68K_SV_STACK_TOP;
    cfg->usp = M68K_STACK_TOP;
    cfg->a[0] = psp;
    cfg->a[1] = end_prog;
    cfg->a[2] = cmd_addr;
    cfg->a[3] = env_addr;
    cfg->a[4] = entry;
    st->fmt = FMT_HUMAN68K;
    m68k_setup_vectors(cfg->entry, false);
    m68k_set_vector(11u, M68K_STUB_HUMAN_DOS);
    m68k_set_vector(47u, M68K_STUB_HUMAN_IOCS);
    return true;
}

// ============================================================
// システムコール・モニター
// ============================================================
static void m68k_do_sgcc(cpu68000_t *c, m68k_state_t *st,
                         const comrun_io_t *io) {
    const uint32_t fn = c->d[0];
    const uint32_t arg = c->d[1];
    if ((fn & 0xFFFFFF00u) == 0x6700u) {
        const unsigned op = fn & 0xFFu;
        uint32_t args[5] = {0u, 0u, 0u, 0u, 0u};
        uint32_t p = c->a[0];
        for (unsigned i = 0u; i < 5u; i++) {
            args[i] = m68k_rd32(p);
            p += 4u;
        }
        c->d[0] = io->gfx_call ? io->gfx_call(op, args) : 0u;
        return;
    }
    if ((fn & 0xFFFFFF00u) == 0x6800u) { // sgcc の libc のファイル（2026-12-19）
        const uint32_t p = c->a[0];
        const uint32_t a0 = m68k_rd32(p), a1 = m68k_rd32(p + 4u), a2 = m68k_rd32(p + 8u);
        char path[128], to[128];
        int32_t r = -1;
        uint8_t *b;
        switch (fn & 0xFFu) {
        case 1u: // open(path, create)
            (void)m68k_guest_path(a0, path, sizeof path, false);
            r = io->f_open(path, a1 != 0u, a1 != 0u);
            break;
        case 2u: // read(h, buf, n)
            b = m68k_guest_ptr(a1, a2);
            if (b) r = io->f_read((int)a0, b, a2);
            break;
        case 3u: // write(h, buf, n)
            b = m68k_guest_ptr(a1, a2);
            if (b) r = io->f_write((int)a0, b, a2);
            break;
        case 4u:
            r = io->f_close((int)a0);
            break;
        case 5u:
            (void)m68k_guest_path(a0, path, sizeof path, false);
            r = io->f_remove(path);
            break;
        case 6u:
            (void)m68k_guest_path(a0, path, sizeof path, false);
            (void)m68k_guest_path(a1, to, sizeof to, false);
            r = io->f_rename(path, to);
            break;
        default:
            break;
        }
        c->d[0] = (uint32_t)r;
        return;
    }
    if (fn == 0u) {
        st->exit_code = (int)(arg & 0xFFu);
        st->exited = true;
    } else if (fn == 1u) {
        io->out_ch((int)(arg & 0xFFu));
        c->d[0] = arg;
    } else {
        c->d[0] = 0u;
    }
}

// 結果のキャリーは、RTE で戻る SR（例外の枠の先頭の語）に書く。今の SR に書いても戻るとき
// 消えるので、誤りがプログラムに届いていなかった（2026-12-19）
static void m68k_os9_ok(cpu68000_t *c) {
    const uint32_t a = m68k_frame_sp(c);
    m68k_wr16(a, (uint16_t)(m68k_rd16(a) & (uint16_t)~CPU68000_SR_C));
}
static void m68k_os9_fail(cpu68000_t *c, uint16_t err) {
    const uint32_t a = m68k_frame_sp(c);
    m68k_wr16(a, (uint16_t)(m68k_rd16(a) | CPU68000_SR_C));
    c->d[1] = (c->d[1] & 0xFFFF0000u) | err;
}
static uint16_t m68k_os9_err(int32_t r) {
    switch (-r) {
    case COMRUN_F_ENOENT: return OS9_E_PNNF;
    case COMRUN_F_EMFILE: return OS9_E_PTHFUL;
    case COMRUN_F_ENOSPC: return OS9_E_FULL;
    case COMRUN_F_EBADF: return OS9_E_BPNUM;
    case COMRUN_F_EACCES: return OS9_E_FNA;
    default: return OS9_E_READ;
    }
}
static void m68k_write_guest(const comrun_io_t *io, uint32_t path,
                             uint32_t addr, uint32_t cnt) {
    for (uint32_t i = 0u; i < cnt; i++) {
        const uint8_t ch = m68k_rd8(addr + i);
        if (path == 2u) io->err_bytes((const char *)&ch, 1u);
        else io->out_ch((int)ch);
    }
}
static void m68k_os9_call(cpu68000_t *c, m68k_state_t *st,
                          const comrun_io_t *io) {
    const uint32_t saved_pc = m68k_frame_pc(c);
    const uint16_t code = m68k_rd16(saved_pc);
    m68k_frame_set_pc(c, saved_pc + 2u);
    switch (code) {
    case OS9_F_EXIT:
        st->exit_code = (int)(c->d[1] & 0xFFu);
        st->exited = true;
        return;
    case OS9_F_MEM:
        c->d[0] = st->data_total;
        c->a[1] = st->data_base + st->data_total;
        m68k_os9_ok(c);
        return;
    case OS9_F_SLEEP:
        c->d[0] = 0u;
        m68k_os9_ok(c);
        return;
    case OS9_F_SRQMEM: { // D0 = 大きさ -> D0 = 取れた大きさ・A2 = 番地
        const uint32_t need = m68k_align16(c->d[0]);
        if (need < c->d[0] || need > st->heap_end - st->heap_next) {
            m68k_os9_fail(c, OS9_E_MEMFUL);
            return;
        }
        c->d[0] = need;
        c->a[2] = st->heap_next;
        st->heap_next += need;
        m68k_os9_ok(c);
        return;
    }
    case OS9_F_SRTMEM: // 返したメモリは使い回さない（プログラムの終わりまで）
        m68k_os9_ok(c);
        return;
    case OS9_F_ID:
        c->d[0] = 1u;
        c->d[1] = 0u;
        c->d[2] = 128u;
        m68k_os9_ok(c);
        return;
    case OS9_F_PERR: {
        const uint16_t num = (uint16_t)c->d[1];
        char b[48];
        const int n = snprintf(b, sizeof b, "ERROR #%03u:%03u\n",
                               (unsigned)((num >> 8) & 0xFFu),
                               (unsigned)(num & 0xFFu));
        if (n > 0) io->err_bytes(b, (unsigned)n);
        m68k_os9_ok(c);
        return;
    }
    case OS9_F_TIME: {
        unsigned hh, mm, ss;
        m68k_time_of_day(io, &hh, &mm, &ss);
        const uint16_t mode = (uint16_t)c->d[0];
        const bool julian = (mode & 1u) != 0u;
        uint32_t tval;
        if (julian) tval = hh * 3600u + mm * 60u + ss;
        else tval = (m68k_bcd(hh) << 16) | (m68k_bcd(mm) << 8) | m68k_bcd(ss);
        uint32_t dval = julian ? (uint32_t)(2461385u + 12u * 0u)
                               : 0x20261215u;
        // 2026-12-15 は火曜日（0 = 日曜）
        c->d[0] = tval;
        c->d[1] = dval;
        c->d[2] = (c->d[2] & 0xFFFF0000u) | 2u;
        if (mode & 2u) {
            const uint32_t ms = io->ms ? io->ms() : 0u;
            c->d[3] = (100u << 16) | ((ms / 10u) % 100u);
        }
        m68k_os9_ok(c);
        return;
    }
    case OS9_I_DUP: {
        const uint16_t path = (uint16_t)c->d[0];
        if (path >= 32u || !st->os9_open[path]) {
            m68k_os9_fail(c, OS9_E_BPNUM);
            return;
        }
        if (st->os9_file[path] != 0u) { // ファイルの写しの番号には対応しない
            m68k_os9_fail(c, OS9_E_BMODE);
            return;
        }
        int np = -1;
        for (int i = 0; i < 32; i++) {
            if (!st->os9_open[i]) {
                np = i;
                break;
            }
        }
        if (np < 0) {
            m68k_os9_fail(c, OS9_E_PTHFUL);
            return;
        }
        st->os9_open[np] = true;
        c->d[0] = (c->d[0] & 0xFFFF0000u) | (uint32_t)np;
        m68k_os9_ok(c);
        return;
    }
    case OS9_I_READ:
    case OS9_I_READLN: {
        const uint16_t path = (uint16_t)c->d[0];
        const uint32_t max = c->d[1];
        const uint32_t buf = c->a[0];
        if (path >= 32u || !st->os9_open[path]) {
            m68k_os9_fail(c, OS9_E_BPNUM);
            return;
        }
        if (st->os9_file[path] != 0u) {
            uint8_t *b = m68k_guest_ptr(buf, max);
            if (!b) {
                m68k_os9_fail(c, OS9_E_READ);
                return;
            }
            const int h = (int)st->os9_file[path] - 1;
            int32_t r = io->f_read(h, b, max);
            if (code == OS9_I_READLN && r > 0) { // CR までで切り、位置を戻す
                int32_t k = 0;
                while (k < r && b[k] != 0x0Du) k++;
                if (k < r) k++;
                if (k < r) (void)io->f_seek(h, k - r, 1);
                r = k;
            }
            if (r < 0 || (r == 0 && max != 0u)) {
                m68k_os9_fail(c, (r < 0) ? m68k_os9_err(r) : OS9_E_EOF);
                return;
            }
            c->d[1] = (uint32_t)r;
            m68k_os9_ok(c);
            return;
        }
        if (path != 0u) {
            m68k_os9_fail(c, OS9_E_BMODE);
            return;
        }
        if (max == 0u) {
            c->d[1] = 0u;
            m68k_os9_ok(c);
            return;
        }
        uint32_t n = 0u;
        bool eof = false;
        while (n < max) {
            bool pipe = false;
            int ch = io->in_get(&pipe);
            if (ch == -2) {
                *io->stopped = true;
                return;
            }
            if (ch < 0) {
                eof = true;
                break;
            }
            if (code == OS9_I_READLN && ch == '\n') ch = '\r';
            m68k_wr8(buf + n, (uint8_t)ch);
            n++;
            if (code == OS9_I_READLN) {
                if (!pipe && ch >= 32) io->out_ch(ch);
                if (ch == '\r') {
                    if (!pipe) io->out_ch('\n');
                    break;
                }
            }
        }
        if (n == 0u && eof) {
            m68k_os9_fail(c, OS9_E_EOF);
            return;
        }
        c->d[1] = n;
        m68k_os9_ok(c);
        return;
    }
    case OS9_I_WRITE:
    case OS9_I_WRITELN: {
        const uint16_t path = (uint16_t)c->d[0];
        const uint32_t count = c->d[1];
        const uint32_t buf = c->a[0];
        if (path >= 32u || !st->os9_open[path]) {
            m68k_os9_fail(c, OS9_E_BPNUM);
            return;
        }
        if (st->os9_file[path] != 0u) {
            uint32_t n = count;
            if (code == OS9_I_WRITELN) {
                n = 0u;
                while (n < count) {
                    n++;
                    if (m68k_rd8(buf + n - 1u) == 0x0Du) break;
                }
            }
            const uint8_t *b = m68k_guest_ptr(buf, n);
            const int32_t r = b ? io->f_write((int)st->os9_file[path] - 1, b, n)
                                : -COMRUN_F_EIO;
            if (r < 0) {
                m68k_os9_fail(c, m68k_os9_err(r));
                return;
            }
            c->d[1] = (uint32_t)r;
            m68k_os9_ok(c);
            return;
        }
        if (path != 1u && path != 2u) {
            m68k_os9_fail(c, OS9_E_BMODE);
            return;
        }
        uint32_t wr = count;
        if (code == OS9_I_WRITELN) {
            uint32_t i = 0u;
            while (i < count) {
                i++;
                if (m68k_rd8(buf + i - 1u) == 0x0Du) break;
            }
            wr = i;
        }
        m68k_write_guest(io, path, buf, wr);
        if (code == OS9_I_WRITELN && wr > 0u &&
            m68k_rd8(buf + wr - 1u) == 0x0Du) {
            if (path == 2u) io->err_bytes("\n", 1u);
            else io->out_ch('\n');
        }
        c->d[1] = wr;
        m68k_os9_ok(c);
        return;
    }
    case OS9_I_GETSTT: {
        const uint16_t path = (uint16_t)c->d[0];
        const uint16_t fn = (uint16_t)c->d[1];
        if (path >= 32u || !st->os9_open[path]) {
            m68k_os9_fail(c, OS9_E_BPNUM);
            return;
        }
        if (fn == 0x06u) { // SS_EOF
            c->d[1] = 0u;
            m68k_os9_ok(c);
            return;
        }
        if (fn == 0x01u) { // SS_Ready
            c->d[1] = 1u;
            m68k_os9_ok(c);
            return;
        }
        if (fn == 0x0Eu) { // SS_DevNm
            m68k_write_cstr(c->a[0], "term");
            c->d[1] = 4u;
            m68k_os9_ok(c);
            return;
        }
        m68k_os9_fail(c, OS9_E_UNKSVC);
        return;
    }
    case OS9_I_SETSTT:
        m68k_os9_fail(c, OS9_E_UNKSVC);
        return;
    case OS9_I_CLOSE: {
        const uint16_t path = (uint16_t)c->d[0];
        if (path >= 32u || !st->os9_open[path] || path <= 2u) {
            m68k_os9_fail(c, OS9_E_BPNUM);
            return;
        }
        st->os9_open[path] = false;
        if (st->os9_file[path] != 0u) {
            const int r = io->f_close((int)st->os9_file[path] - 1);
            st->os9_file[path] = 0u;
            if (r < 0) {
                m68k_os9_fail(c, m68k_os9_err(r));
                return;
            }
        }
        m68k_os9_ok(c);
        return;
    }
    case OS9_I_SEEK: { // D0 = 番号、D1 = 頭からの位置
        const uint16_t path = (uint16_t)c->d[0];
        if (path >= 32u || !st->os9_open[path] || st->os9_file[path] == 0u) {
            m68k_os9_fail(c, OS9_E_BPNUM);
            return;
        }
        const int32_t r = io->f_seek((int)st->os9_file[path] - 1, (int32_t)c->d[1], 0);
        if (r < 0) m68k_os9_fail(c, m68k_os9_err(r));
        else m68k_os9_ok(c);
        return;
    }
    case OS9_I_DELETE: {
        char name[128];
        c->a[0] += m68k_guest_path(c->a[0], name, sizeof name, true);
        const int r = io->f_remove(name);
        if (r < 0) m68k_os9_fail(c, m68k_os9_err(r));
        else m68k_os9_ok(c);
        return;
    }
    case OS9_I_OPEN:
    case OS9_I_CREATE: {
        char name[128];
        int np = -1;
        for (int i = 0; i < 32 && np < 0; i++)
            if (!st->os9_open[i]) np = i;
        if (np < 0) {
            m68k_os9_fail(c, OS9_E_PTHFUL);
            return;
        }
        const uint32_t n = m68k_guest_path(c->a[0], name, sizeof name, true);
        if (code == OS9_I_CREATE) { // もうあるものは作れない（OS-9 の決まり）
            const int old = io->f_open(name, false, false);
            if (old >= 0) {
                (void)io->f_close(old);
                m68k_os9_fail(c, OS9_E_CEF);
                return;
            }
        }
        const int h = io->f_open(name, code == OS9_I_CREATE, false);
        if (h < 0) {
            m68k_os9_fail(c, m68k_os9_err(h));
            return;
        }
        st->os9_open[np] = true;
        st->os9_file[np] = (uint8_t)(h + 1);
        c->a[0] += n;
        c->d[0] = (c->d[0] & 0xFFFF0000u) | (uint32_t)np;
        m68k_os9_ok(c);
        return;
    }
    default:
        m68k_os9_fail(c, OS9_E_UNKSVC);
        return;
    }
}

static void m68k_cpm_set_d0(cpu68000_t *c, uint32_t v) { c->d[0] = v; }
static void m68k_cpm_bdos(cpu68000_t *c, m68k_state_t *st,
                          const comrun_io_t *io) {
    const uint32_t fn = c->d[0] & 0xFFFFu;
    const uint32_t param = c->d[1];
    uint32_t ret = 0u;
    switch (fn) {
    case 0u:
        st->exit_code = 0;
        st->exited = true;
        return;
    case 1u: {
        bool pipe = false;
        int ch = io->in_get(&pipe);
        if (ch == -2) {
            *io->stopped = true;
            return;
        }
        const bool eof = (ch < 0);
        if (eof) ch = 0x1A;
        else if (!pipe && ch >= 32) io->out_ch(ch);
        ret = (uint16_t)ch;
        break;
    }
    case 2u:
        io->out_ch((int)(param & 0xFFu));
        ret = 0u;
        break;
    case 6u: {
        const uint8_t sub = (uint8_t)(param & 0xFFu);
        if (sub == 0xFFu) {
            bool pipe = false;
            int ch = io->in_get(&pipe);
            if (ch == -2) {
                *io->stopped = true;
                return;
            }
            if (ch < 0) ch = 0x1A;
            ret = (uint16_t)ch;
        } else if (sub == 0xFEu) {
            ret = io->in_status() ? 0xFFu : 0u;
        } else {
            io->out_ch((int)sub);
            ret = 0u;
        }
        break;
    }
    case 9u: {
        uint32_t p = param;
        for (unsigned i = 0u; i < 65536u; i++) {
            const uint8_t ch = m68k_rd8(p++);
            if (ch == '$' || ch == 0u) break;
            io->out_ch((int)ch);
        }
        ret = 0u;
        break;
    }
    case 10u: {
        uint32_t p = param;
        const unsigned max = m68k_rd8(p);
        uint8_t line[256];
        unsigned n = 0u;
        io->read_line_echo(NULL, true, line, max > 255u ? 255u : max, &n);
        m68k_wr8(p + 1u, (uint8_t)n);
        for (unsigned i = 0u; i < n; i++) m68k_wr8(p + 2u + i, line[i]);
        ret = 0u;
        break;
    }
    case 11u:
        ret = io->in_status() ? 0xFFu : 0u;
        break;
    case 12u:
        ret = 0x2022u; // CP/M-68K 1.1
        break;
    case 26u: // DMA の番地
        st->cpm_dma = param;
        ret = 0u;
        break;
    case 13u:
        st->cpm_dma = 0x480u;
        ret = 0u;
        break;
    case 14u:
    case 25u:
    case 32u:
    case 37u:
    case 48u:
        ret = 0u;
        break;
    case 17u:
    case 18u:
        ret = 0x00FFu;
        break;
    case 15u:
    case 16u:
    case 19u:
    case 20u:
    case 21u:
    case 22u:
    case 23u:
    case 33u:
    case 34u:
    case 35u:
    case 36u:
    case 40u: {
        // CP/M-68K の FCB は R0〜R2 の並びが CP/M 2.2 と逆（R0 が上位）
        uint8_t *fcb = m68k_guest_ptr(param, 36u);
        uint8_t *dma = m68k_guest_ptr(st->cpm_dma, 128u);
        if (!fcb || !dma) {
            ret = 0x00FFu;
            break;
        }
        const bool rnd = (fn >= 33u);
        uint8_t t = fcb[33];
        if (rnd) {
            fcb[33] = fcb[35];
            fcb[35] = t;
        }
        ret = io->f_cpm((uint8_t)fn, fcb, dma);
        if (rnd) {
            t = fcb[33];
            fcb[33] = fcb[35];
            fcb[35] = t;
        }
        break;
    }
    default:
        ret = 0xFFFFu;
        break;
    }
    m68k_cpm_set_d0(c, ret);
}

static void m68k_cpm_bios(cpu68000_t *c, m68k_state_t *st,
                          const comrun_io_t *io) {
    const uint32_t fn = c->d[0] & 0xFFu;
    uint32_t ret = 0u;
    switch (fn) {
    case 0u:
    case 1u:
        st->exit_code = 0;
        st->exited = true;
        return;
    case 2u:
        ret = io->in_status() ? 0xFFu : 0u;
        break;
    case 3u: {
        bool pipe = false;
        int ch = io->in_get(&pipe);
        if (ch == -2) {
            *io->stopped = true;
            return;
        }
        if (ch < 0) ch = 0x1A;
        ret = (uint16_t)ch;
        break;
    }
    case 4u:
        io->out_ch((int)(c->d[1] & 0xFFu));
        ret = 0u;
        break;
    default:
        ret = 0u;
        break;
    }
    m68k_cpm_set_d0(c, ret);
}

static void m68k_human_set_d0(cpu68000_t *c, int32_t v) {
    c->d[0] = (uint32_t)v;
}
static int32_t m68k_human_malloc(m68k_state_t *st, uint32_t len) {
    const uint32_t avail = st->heap_end >= st->heap_next
                               ? st->heap_end - st->heap_next
                               : 0u;
    if (len >= 0xFFFFF0u) return (int32_t)(0x81000000u | (avail & 0x00FFFFFFu));
    const uint32_t need = (len + 16u + 15u) & ~15u;
    if (need < len || need > avail) {
        return (int32_t)(0x81000000u | (avail & 0x00FFFFFFu));
    }
    const uint32_t base = st->heap_next;
    st->heap_next += need;
    return (int32_t)(base + 16u);
}
static int32_t m68k_human_err(int32_t r) {
    switch (-r) {
    case COMRUN_F_ENOENT: return -2;
    case COMRUN_F_EMFILE: return -4;
    case COMRUN_F_EACCES: return -19; // 書き込めない
    case COMRUN_F_EBADF: return -6;
    case COMRUN_F_ENOSPC: return -23;
    default: return -1;
    }
}
#define HUMAN_H0 5 // 0〜4 は標準の口
static void m68k_human_dos(cpu68000_t *c, m68k_state_t *st,
                           const comrun_io_t *io) {
    const uint32_t sp = m68k_frame_pc(c);
    const uint16_t op = m68k_rd16(sp);
    m68k_frame_set_pc(c, sp + 2u);
    if ((op >> 8) != 0xFFu) {
        m68k_badf(st, "unsupported Human68k F-line opcode $%04x", (unsigned)op);
        return;
    }
    uint8_t code = (uint8_t)(op & 0xFFu);
    if (code >= 0x80u && code <= 0xAFu) code = (uint8_t)(code - 0x30u);
    const uint32_t usp = c->usp;
    switch (code) {
    case 0x00u: // _EXIT
        st->exit_code = 0;
        st->exited = true;
        return;
    case 0x01u: { // _GETCHAR
        bool pipe = false;
        int ch = io->in_get(&pipe);
        if (ch == -2) {
            *io->stopped = true;
            return;
        }
        if (ch < 0) ch = 0x1A;
        else if (!pipe && ch >= 32) io->out_ch(ch);
        m68k_human_set_d0(c, ch);
        return;
    }
    case 0x02u: // _PUTCHAR
        io->out_ch((int)(m68k_rd16(usp) & 0xFFu));
        m68k_human_set_d0(c, 0);
        return;
    case 0x06u: { // _INPOUT
        const uint8_t sub = (uint8_t)(m68k_rd16(usp) & 0xFFu);
        if (sub == 0xFFu) {
            if (io->in_status()) {
                bool pipe = false;
                const int ch = io->in_get(&pipe);
                m68k_human_set_d0(c, ch >= 0 ? ch : 0);
            } else {
                m68k_human_set_d0(c, 0);
            }
        } else if (sub == 0xFEu) {
            m68k_human_set_d0(c, io->in_status() ? -1 : 0);
        } else {
            io->out_ch((int)sub);
            m68k_human_set_d0(c, 0);
        }
        return;
    }
    case 0x07u: // _INKEY
    case 0x08u: { // _GETC
        bool pipe = false;
        int ch = io->in_get(&pipe);
        if (ch == -2) {
            *io->stopped = true;
            return;
        }
        if (ch < 0) ch = 0x1A;
        m68k_human_set_d0(c, ch);
        return;
    }
    case 0x09u: // _PRINT
        m68k_out_cstr(io, m68k_rd32(usp), false);
        m68k_human_set_d0(c, 0);
        return;
    case 0x0Au: { // _GETS
        const uint32_t buf = m68k_rd32(usp);
        const unsigned max = m68k_rd8(buf);
        uint8_t line[256];
        unsigned n = 0u;
        io->read_line_echo(NULL, true, line, max > 255u ? 255u : max, &n);
        m68k_wr8(buf + 1u, (uint8_t)n);
        for (unsigned i = 0u; i < n; i++) m68k_wr8(buf + 2u + i, line[i]);
        m68k_wr8(buf + 2u + n, 0u);
        m68k_human_set_d0(c, (int32_t)n);
        return;
    }
    case 0x0Bu: // _KEYSNS
        m68k_human_set_d0(c, io->in_status() ? -1 : 0);
        return;
    case 0x0Cu: { // _KFLUSH
        const uint16_t mode = m68k_rd16(usp);
        if (mode == 0x01u || mode == 0x07u || mode == 0x08u) {
            bool pipe = false;
            int ch = io->in_get(&pipe);
            if (ch == -2) {
                *io->stopped = true;
                return;
            }
            if (ch < 0) ch = 0x1A;
            m68k_human_set_d0(c, ch);
        } else {
            m68k_human_set_d0(c, 0);
        }
        return;
    }
    case 0x0Du: // _FFLUSH
        io->out_flush();
        m68k_human_set_d0(c, 0);
        return;
    case 0x0Eu: // _CHGDRV
        m68k_human_set_d0(c, 1);
        return;
    case 0x0Fu: { // _DRVCTRL
        const uint16_t drv = m68k_rd16(usp);
        m68k_human_set_d0(c, (drv > 26u && drv < 256u) ? -15 : 2);
        return;
    }
    case 0x10u: // _CONSNS
        m68k_human_set_d0(c, -1);
        return;
    case 0x11u:
    case 0x12u:
    case 0x13u:
        m68k_human_set_d0(c, 0);
        return;
    case 0x19u: // _CURDRV
        m68k_human_set_d0(c, 0);
        return;
    case 0x1Bu: { // _FGETC
        const int16_t hdl = (int16_t)m68k_rd16(usp);
        if (hdl != 0) {
            m68k_human_set_d0(c, -6);
            return;
        }
        bool pipe = false;
        int ch = io->in_get(&pipe);
        if (ch == -2) {
            *io->stopped = true;
            return;
        }
        m68k_human_set_d0(c, ch < 0 ? -1 : ch);
        return;
    }
    case 0x1Du: { // _FPUTC
        const uint16_t ch = m68k_rd16(usp);
        const int16_t hdl = (int16_t)m68k_rd16(usp + 2u);
        if (hdl == 1) {
            io->out_ch((int)(ch & 0xFFu));
            m68k_human_set_d0(c, 1);
        } else if (hdl == 2) {
            const char b = (char)(ch & 0xFFu);
            io->err_bytes(&b, 1u);
            m68k_human_set_d0(c, 1);
        } else {
            m68k_human_set_d0(c, -6);
        }
        return;
    }
    case 0x1Eu: { // _FPUTS
        const uint32_t ptr = m68k_rd32(usp);
        const int16_t hdl = (int16_t)m68k_rd16(usp + 4u);
        if (hdl == 1 || hdl == 2) {
            unsigned n = 0u;
            for (; n < 65536u; n++) {
                const uint8_t ch = m68k_rd8(ptr + n);
                if (ch == 0u) break;
                if (hdl == 1) io->out_ch((int)ch);
                else io->err_bytes((const char *)&ch, 1u);
            }
            m68k_human_set_d0(c, (int32_t)n);
        } else {
            m68k_human_set_d0(c, -6);
        }
        return;
    }
    case 0x1Fu: // _ALLCLOSE
        m68k_human_set_d0(c, 0);
        return;
    case 0x20u: // _SUPER (未対応: 特権の切り替えはしない)
        m68k_human_set_d0(c, 0);
        return;
    case 0x27u: { // _GETTIM2
        unsigned hh, mm, ss;
        m68k_time_of_day(io, &hh, &mm, &ss);
        m68k_human_set_d0(c, (int32_t)((hh << 16) | (mm << 8) | ss));
        return;
    }
    case 0x2Au: // _GETDATE
        // 2026-12-15、火曜日（0 = 日曜）
        m68k_human_set_d0(c, (int32_t)((2u << 16) | (46u << 9) |
                                       (12u << 5) | 15u));
        return;
    case 0x2Cu: { // _GETTIME
        unsigned hh, mm, ss;
        m68k_time_of_day(io, &hh, &mm, &ss);
        m68k_human_set_d0(c, (int32_t)((hh << 11) | (mm << 5) | (ss / 2u)));
        return;
    }
    case 0x30u: // _VERNUM
        m68k_human_set_d0(c, 0x36380302);
        return;
    case 0x32u:
        m68k_human_set_d0(c, -1);
        return;
    case 0x33u:
        m68k_human_set_d0(c, 1);
        return;
    case 0x35u: { // _INTVCG
        const uint16_t v = m68k_rd16(usp);
        m68k_human_set_d0(c, v < 64u ? (int32_t)m68k_rd32((uint32_t)v * 4u) : 0);
        return;
    }
    case 0x36u:
        m68k_human_set_d0(c, -15);
        return;
    case 0x3Eu: { // _CLOSE
        const int16_t hdl = (int16_t)m68k_rd16(usp);
        if (hdl < HUMAN_H0) {
            m68k_human_set_d0(c, 0);
            return;
        }
        const int r = io->f_close(hdl - HUMAN_H0);
        m68k_human_set_d0(c, (r < 0) ? m68k_human_err(r) : 0);
        return;
    }
    case 0x3Fu: { // _READ
        const int16_t hdl = (int16_t)m68k_rd16(usp);
        const uint32_t buf = m68k_rd32(usp + 2u);
        const uint32_t len = m68k_rd32(usp + 6u);
        if (hdl >= HUMAN_H0) {
            uint8_t *b = m68k_guest_ptr(buf, len);
            const int32_t r = b ? io->f_read(hdl - HUMAN_H0, b, len) : -COMRUN_F_EIO;
            m68k_human_set_d0(c, (r < 0) ? m68k_human_err(r) : r);
            return;
        }
        if (hdl != 0) {
            m68k_human_set_d0(c, -6);
            return;
        }
        uint32_t n = 0u;
        while (n < len) {
            bool pipe = false;
            const int ch = io->in_get(&pipe);
            if (ch == -2) {
                *io->stopped = true;
                return;
            }
            if (ch < 0) break;
            m68k_wr8(buf + n, (uint8_t)ch);
            n++;
        }
        m68k_human_set_d0(c, (int32_t)n);
        return;
    }
    case 0x40u: { // _WRITE
        const int16_t hdl = (int16_t)m68k_rd16(usp);
        const uint32_t buf = m68k_rd32(usp + 2u);
        const uint32_t len = m68k_rd32(usp + 6u);
        if (hdl >= HUMAN_H0) {
            const uint8_t *b = m68k_guest_ptr(buf, len);
            const int32_t r = b ? io->f_write(hdl - HUMAN_H0, b, len) : -COMRUN_F_EIO;
            m68k_human_set_d0(c, (r < 0) ? m68k_human_err(r) : r);
            return;
        }
        if (hdl != 1 && hdl != 2) {
            m68k_human_set_d0(c, -6);
            return;
        }
        for (uint32_t i = 0u; i < len; i++) {
            const uint8_t ch = m68k_rd8(buf + i);
            if (hdl == 1) io->out_ch((int)ch);
            else io->err_bytes((const char *)&ch, 1u);
        }
        m68k_human_set_d0(c, (int32_t)len);
        return;
    }
    case 0x42u: { // _SEEK
        const int16_t hdl = (int16_t)m68k_rd16(usp);
        if (hdl >= HUMAN_H0) {
            const int32_t r = io->f_seek(hdl - HUMAN_H0, (int32_t)m68k_rd32(usp + 2u),
                                         (int)m68k_rd16(usp + 6u));
            m68k_human_set_d0(c, (r < 0) ? ((-r == COMRUN_F_EBADF) ? -6 : -25) : r);
            return;
        }
        m68k_human_set_d0(c, hdl <= 2 ? 0 : -6);
        return;
    }
    case 0x44u: { // _IOCTRL
        const uint16_t mode = m68k_rd16(usp);
        const uint16_t fno = m68k_rd16(usp + 2u);
        int32_t r = 0;
        if (mode == 0u) {
            if (fno == 0u) r = 0x80C1;
            else if (fno == 1u || fno == 2u) r = 0x80C2;
        } else if (mode == 6u) {
            if (fno == 0u) r = 0xFF;
        } else if (mode == 7u) {
            if (fno == 1u || fno == 2u) r = 0xFF;
        }
        m68k_human_set_d0(c, r);
        return;
    }
    case 0x45u:
    case 0x46u:
        m68k_human_set_d0(c, -14);
        return;
    case 0x47u: { // _CURDIR
        const uint32_t buf = m68k_rd32(usp + 2u);
        m68k_write_cstr(buf, "");
        m68k_human_set_d0(c, 0);
        return;
    }
    case 0x48u: // _MALLOC
        m68k_human_set_d0(c, m68k_human_malloc(st, m68k_rd32(usp)));
        return;
    case 0x49u: // _MFREE
        m68k_human_set_d0(c, 0);
        return;
    case 0x4Au: { // _SETBLOCK
        const uint32_t ptr = m68k_rd32(usp);
        const uint32_t newlen = m68k_rd32(usp + 4u);
        (void)ptr;
        (void)newlen;
        m68k_human_set_d0(c, 0);
        return;
    }
    case 0x4Bu: // _EXEC
        m68k_human_set_d0(c, -1);
        return;
    case 0x4Cu: // _EXIT2
        st->exit_code = (int)(m68k_rd16(usp) & 0xFFu);
        st->exited = true;
        return;
    case 0x4Du: // _WAIT
        m68k_human_set_d0(c, -1);
        return;
    case 0x51u: // _GETPDB
        m68k_human_set_d0(c, (int32_t)(st->human_psp + 16u));
        return;
    case 0x58u: { // _MALLOC2
        const uint32_t ptr = m68k_rd16(usp);
        (void)ptr;
        m68k_human_set_d0(c,
                          m68k_human_malloc(st, m68k_rd32(usp + 2u)));
        return;
    }
    case 0x3Cu:   // _CREATE
    case 0x3Du: { // _OPEN（読み書きの別は見ない）
        char path[128];
        const bool create = ((op & 0xFFu) == 0x3Cu);
        (void)m68k_guest_path(m68k_rd32(usp), path, sizeof path, false);
        const int h = io->f_open(path, create, create);
        m68k_human_set_d0(c, (h < 0) ? m68k_human_err(h) : (h + HUMAN_H0));
        return;
    }
    case 0x41u: { // _DELETE
        char path[128];
        (void)m68k_guest_path(m68k_rd32(usp), path, sizeof path, false);
        const int r = io->f_remove(path);
        m68k_human_set_d0(c, (r < 0) ? m68k_human_err(r) : 0);
        return;
    }
    case 0x56u: { // _RENAME
        char path[128], to[128];
        (void)m68k_guest_path(m68k_rd32(usp), path, sizeof path, false);
        (void)m68k_guest_path(m68k_rd32(usp + 4u), to, sizeof to, false);
        const int r = io->f_rename(path, to);
        m68k_human_set_d0(c, (r < 0) ? ((-r == COMRUN_F_EACCES) ? -22 : m68k_human_err(r)) : 0);
        return;
    }
    case 0x43u: // _CHMOD
    case 0x39u: // _MKDIR
    case 0x3Au: // _RMDIR
    case 0x3Bu: // _CHDIR
        m68k_human_set_d0(c, -2);
        return;
    default:
        m68k_human_set_d0(c, -1);
        return;
    }
}

static void m68k_human_iocs(cpu68000_t *c, m68k_state_t *st,
                            const comrun_io_t *io) {
    const uint32_t fn = c->d[0] & 0xFFu;
    switch (fn) {
    case 0x00u: { // _B_KEYINP
        bool pipe = false;
        int ch = io->in_get(&pipe);
        if (ch == -2) {
            *io->stopped = true;
            return;
        }
        if (ch < 0) ch = 0x1A;
        c->d[0] = (uint32_t)ch;
        return;
    }
    case 0x01u: // _B_KEYSNS
        c->d[0] = io->in_status() ? 0x00010000u : 0u;
        return;
    case 0x10u: // _CRTMOD
    case 0x1Eu: // _B_CURON
    case 0x1Fu: // _B_CUROFF
        c->d[0] = 0u;
        return;
    case 0x20u: { // _B_PUTC
        const uint16_t ch = (uint16_t)(c->d[1] & 0xFFFFu);
        if (ch == 0x1Au) {
            c->d[0] = 0u;
        } else {
            if (ch >= 0x100u) io->out_ch((int)(ch >> 8));
            io->out_ch((int)(ch & 0xFFu));
            c->d[0] = 0u;
        }
        return;
    }
    case 0x21u: { // _B_PRINT
        const uint32_t p = c->a[1];
        unsigned n = 0u;
        for (; n < 65536u; n++) {
            const uint8_t ch = m68k_rd8(p + n);
            if (ch == 0u) break;
            io->out_ch((int)ch);
        }
        c->a[1] = p + n;
        c->d[0] = 0u;
        return;
    }
    case 0x2Fu: // _B_PUTMES
        m68k_out_cstr(io, c->a[1], false);
        c->d[0] = 0u;
        return;
    case 0x22u: // _B_COLOR
    case 0x23u: // _B_LOCATE
    case 0x24u:
    case 0x25u:
    case 0x26u:
    case 0x27u:
    case 0x28u:
    case 0x29u:
    case 0x2Au:
    case 0x2Bu:
    case 0x2Cu:
    case 0x2Du:
    case 0x2Eu:
        c->d[0] = 0u;
        return;
    case 0x7Fu: { // _ONTIME
        const uint32_t ms = io->ms ? io->ms() : 0u;
        c->d[0] = ms / 10u;
        return;
    }
    case 0x81u: // _B_SUPER
        c->d[0] = 0u;
        return;
    case 0x82u: // _B_BPEEK
        c->d[0] = (c->d[0] & 0xFFFFFF00u) | m68k_rd8(c->a[1]);
        c->a[1] += 1u;
        return;
    case 0x83u: // _B_WPEEK
        c->d[0] = (c->d[0] & 0xFFFF0000u) | m68k_rd16(c->a[1]);
        c->a[1] += 2u;
        return;
    case 0x84u: // _B_LPEEK
        c->d[0] = m68k_rd32(c->a[1]);
        c->a[1] += 4u;
        return;
    default:
        (void)st;
        return;
    }
}

// ============================================================
// 入口
// ============================================================
int comrun_run_m68k(const uint8_t *file, uint32_t len, int argc, char **argv,
                    const comrun_io_t *io) {
    m68k_state_t st;
    m68k_cfg_t cfg;
    memset(&st, 0, sizeof st);
    memset(&cfg, 0, sizeof cfg);
    m68k_mem_reset();
    const char *why = NULL;
    bool loaded = false;
    if (len >= 0x48u && m68k_be16(file) == 0x4AFCu) {
        loaded = m68k_load_os9(file, len, argc, argv, &cfg, &why, &st);
    } else if (len >= 28u && (m68k_be16(file) == 0x601Au ||
                              m68k_be16(file) == 0x601Bu)) {
        loaded = m68k_load_cpm(file, len, argc, argv, &cfg, &why, &st);
    } else if (len >= 0x40u && m68k_be16(file) == 0x4855u) {
        loaded = m68k_load_human(file, len, argc, argv, &cfg, &why, &st);
    } else if (m68k_is_sgcc(file, len)) {
        loaded = m68k_load_sgcc(file, len, argc, argv, &cfg, &why, &st);
    } else {
        why = "not a 68000 program (need sgcc image, OS-9 module, "
              "CP/M-68K .68K or Human68k .X)";
    }
    if (!loaded) {
        char b[256];
        const int n = snprintf(b, sizeof b, "comrun: %s\n",
                               why ? why : "bad 68000 image");
        if (n > 0) io->err_bytes(b, (unsigned)n);
        return 2;
    }
    cpu68000_t cpu;
    cpu68000_init(&cpu, m68k_rd_cb, m68k_wr_cb, NULL);
    cpu68000_reset(&cpu);
    if (cfg.user_mode) {
        cpu.sr = 0u;
        cpu.ssp = cfg.ssp;
        cpu.usp = cfg.usp;
        for (int i = 0; i < 8; i++) cpu.d[i] = cfg.d[i];
        for (int i = 0; i < 7; i++) cpu.a[i] = cfg.a[i];
    } else if (cfg.is_sgcc) {
        cpu.a[5] = cfg.a[5]; // フラット画像のコマンド行
    }
    uint32_t slices = 0u;
    for (;;) {
        if (st.exited) break;
        if (st.bad) break;
        if (*io->stopped) break;
        if (io->stop_requested && io->stop_requested()) {
            *io->stopped = true;
            break;
        }
        const uint32_t pc = cpu.pc;
        if (pc >= M68K_STUB_BASE &&
            pc < M68K_STUB_BASE + M68K_STUB_SLOTS * 4u &&
            ((pc - M68K_STUB_BASE) & 3u) == 0u) {
            const unsigned slot = (pc - M68K_STUB_BASE) / 4u;
            bool handled = true;
            if (slot == M68K_STUB_SGCC) {
                m68k_do_sgcc(&cpu, &st, io);
            } else if (slot == M68K_STUB_OS9) {
                m68k_os9_call(&cpu, &st, io);
            } else if (slot == M68K_STUB_CPM_BDOS) {
                m68k_cpm_bdos(&cpu, &st, io);
            } else if (slot == M68K_STUB_CPM_BIOS) {
                m68k_cpm_bios(&cpu, &st, io);
            } else if (slot == M68K_STUB_HUMAN_DOS) {
                m68k_human_dos(&cpu, &st, io);
            } else if (slot == M68K_STUB_HUMAN_IOCS) {
                m68k_human_iocs(&cpu, &st, io);
            } else if (slot == M68K_STUB_CPM_RET) {
                st.exit_code = 0;
                st.exited = true;
            } else if (slot >= M68K_STUB_EXC0 &&
                       slot < M68K_STUB_EXC0 + 64u) {
                const unsigned vec = slot - M68K_STUB_EXC0;
                const uint32_t fpc = m68k_rd32(m68k_frame_sp(&cpu) + 2u);
                char b[128];
                const int n = snprintf(b, sizeof b,
                                       "comrun: 68000 exception %u at $%06x\n",
                                       vec, (unsigned)fpc);
                if (n > 0) io->err_bytes(b, (unsigned)n);
                return 2;
            } else {
                handled = false;
            }
            if (st.bad) break;
            if (st.exited || *io->stopped) break;
            if (!handled) {
                char b[96];
                const int n = snprintf(b, sizeof b,
                                       "comrun: 68000 reached stub $%06x\n",
                                       (unsigned)pc);
                if (n > 0) io->err_bytes(b, (unsigned)n);
                return 2;
            }
            (void)cpu68000_step(&cpu); // スタブの RTE
            continue;
        }
        if (cpu.stopped) {
            char b[96];
            const int n = snprintf(b, sizeof b,
                                   "comrun: 68000 STOP at $%06x\n",
                                   (unsigned)cpu.pc);
            if (n > 0) io->err_bytes(b, (unsigned)n);
            return 2;
        }
        if (cpu.halted) {
            io->err_str("comrun: 68000 halted\n");
            return 2;
        }
        const uint32_t used = cpu68000_step(&cpu);
        if (used == 0u) {
            io->err_str("comrun: 68000 stopped unexpectedly\n");
            return 2;
        }
        slices++;
        if ((slices & 0x3FFFu) == 0u) {
            io->out_flush();
            if (io->yield) io->yield();
        }
    }
    io->out_flush();
    if (st.bad) {
        char b[256];
        const int n = snprintf(b, sizeof b, "comrun: %s\n", st.bad_msg);
        if (n > 0) io->err_bytes(b, (unsigned)n);
        return 2;
    }
    if (*io->stopped) return 130;
    return st.exit_code;
}
