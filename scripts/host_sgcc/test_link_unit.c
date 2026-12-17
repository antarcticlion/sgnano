// test_link_unit.c — sgcc のリンカースクリプト配置エンジン単体試験（2026-12-15）
#include "sgcc_link.h"
#include <stdio.h>
#include <string.h>

static int g_ok, g_ng;
static void check(int cond, const char *msg) {
    if (cond) g_ok++;
    else { g_ng++; fprintf(stderr, "FAIL: %s\n", msg); }
}

static sgcc_link_script_t *parse(const char *text, sgcc_diag_t *d) {
    memset(d, 0, sizeof *d);
    return sgcc_link_parse_string(text, "unit.ld", d);
}

static void test_layout(void) {
    const char *script =
        "ENTRY(main)\n"
        "MEMORY {\n"
        "  rom (rx)  : ORIGIN = 0x1000, LENGTH = 64K\n"
        "  ram (rwx) : ORIGIN = 0x2004, LENGTH = 0x1000\n"
        "}\n"
        "SECTIONS {\n"
        "  .text 0x1000 : {\n"
        "    *(.text)\n"
        "    __text_end = .;\n"
        "    *(.text.*)\n"
        "    *(.rodata .rodata.*)\n"
        "  } > rom\n"
        "  .data ALIGN(0x100) : { KEEP(*(.data .data.*)) } > ram AT> rom\n"
        "  .bss (NOLOAD) : { *(.bss .bss.* COMMON) } > ram\n"
        "  .special : AT(0x5000) { *(.special) } > ram\n"
        "  /DISCARD/ : { *(.comment) }\n"
        "  __stack_top = ORIGIN(ram) + LENGTH(ram);\n"
        "  __data_size = SIZEOF(.data);\n"
        "  PROVIDE(__provided = 0x55);\n"
        "  __text_end2 = ADDR(.text) + SIZEOF(.text);\n"
        "}\n";
    sgcc_diag_t d;
    sgcc_link_script_t *ls = parse(script, &d);
    check(ls != NULL, "parse layout script");
    if (!ls) return;
    sgcc_link_chunk_t ch[7];
    memset(ch, 0, sizeof ch);
    ch[0].name = ".text"; ch[0].owner = "func"; ch[0].size = 0x10; ch[0].align = 4;
    ch[1].name = ".text.hot"; ch[1].owner = "hot"; ch[1].size = 8; ch[1].align = 4;
    ch[2].name = ".rodata"; ch[2].owner = "str"; ch[2].size = 4; ch[2].align = 4;
    ch[3].name = ".data"; ch[3].owner = "g"; ch[3].size = 8; ch[3].align = 4;
    ch[4].name = ".special"; ch[4].owner = "sp"; ch[4].size = 4; ch[4].align = 4;
    ch[5].name = ".bss"; ch[5].owner = "b"; ch[5].size = 0x10; ch[5].align = 4;
    ch[6].name = ".comment"; ch[6].owner = "c"; ch[6].size = 4; ch[6].align = 1;
    check(sgcc_link_layout(ls, ch, 7, &d), "layout succeeds");
    if (d.has_error) fprintf(stderr, "layout diag: %s\n", d.msg);
    check(ch[0].placed && ch[0].vma == 0x1000, ".text at 0x1000");
    check(ch[1].placed && ch[1].vma == 0x1010, ".text.hot after .text");
    check(ch[2].placed && ch[2].vma == 0x1018, ".rodata after .text.hot");
    check(ch[3].placed && ch[3].vma == 0x2100, ".data aligned in RAM");
    check(ch[3].lma == 0x101c, ".data LMA follows .text in ROM");
    check(ch[4].placed && ch[4].lma == 0x5000, ".special AT(0x5000)");
    check(ch[5].placed && ch[5].vma == 0x2108 && ch[5].noload,
          ".bss NOLOAD after .data in RAM");
    check(ch[6].discarded && !ch[6].placed, ".comment matched by /DISCARD/");
    uint32_t v = 0;
    check(sgcc_link_symbol(ls, "__stack_top", &v) && v == 0x3004,
          "ORIGIN/LENGTH symbol");
    check(sgcc_link_symbol(ls, "__data_size", &v) && v == 8, "SIZEOF symbol");
    check(sgcc_link_symbol(ls, "__provided", &v) && v == 0x55, "PROVIDE symbol");
    check(sgcc_link_symbol(ls, "__text_end", &v) && v == 0x1010,
          "location counter symbol inside output section");
    check(sgcc_link_symbol(ls, "__text_end2", &v) && v == 0x101c,
          "ADDR/SIZEOF symbol");
    check(sgcc_link_entry(ls) && strcmp(sgcc_link_entry(ls), "main") == 0,
          "ENTRY name");
    int nout = 0;
    const sgcc_link_output_t *outs = sgcc_link_outputs(ls, &nout);
    check(nout == 4 && outs[0].vma == 0x1000 && outs[0].lma == 0x1000,
          "output section results");
    sgcc_link_free(ls);
}

static void expect_error(const char *text, const char *needle, const char *what) {
    sgcc_diag_t d;
    sgcc_link_script_t *ls = parse(text, &d);
    if (!ls) {
        check(strstr(d.msg, needle) != NULL, what);
        return;
    }
    sgcc_link_chunk_t ch[2];
    memset(ch, 0, sizeof ch);
    ch[0].name = ".text"; ch[0].size = 0x10; ch[0].align = 1;
    ch[1].name = ".odd"; ch[1].size = 4; ch[1].align = 1;
    bool ok = sgcc_link_layout(ls, ch, 2, &d);
    check(!ok && strstr(d.msg, needle) != NULL, what);
    if (ok) { fprintf(stderr, "unexpected success: %s\n", what); }
    sgcc_link_free(ls);
}

static void test_errors(void) {
    expect_error("SECTIONS { .text 0x100 : { *(.text) } }\n",
                 "is not placed", "unplaced input section error");
        expect_error("MEMORY { rom : ORIGIN = 0x100, LENGTH = 0x100 }\n"
                 "SECTIONS { .text : { *(.text) } > rom .odd : { *(.odd) } > nope }\n",
                 "unknown MEMORY region", "unknown MEMORY region error");
    {
        sgcc_diag_t d;
        sgcc_link_script_t *ls = parse(
            "MEMORY { rom : ORIGIN = 0x100, LENGTH = 8 }\n"
            "SECTIONS { .text : { *(.text) } > rom .odd : { *(.odd) } > rom }\n", &d);
        check(ls != NULL, "parse overflow script");
        if (ls) {
            sgcc_link_chunk_t ch[2];
            memset(ch, 0, sizeof ch);
            ch[0].name = ".text"; ch[0].size = 8; ch[0].align = 1;
            ch[1].name = ".odd"; ch[1].size = 4; ch[1].align = 1;
            bool ok = sgcc_link_layout(ls, ch, 2, &d);
            check(!ok && strstr(d.msg, "overflows MEMORY") != NULL,
                  "MEMORY length overflow error");
            sgcc_link_free(ls);
        }
    }
    {
        sgcc_diag_t d;
        sgcc_link_script_t *ls = parse(
            "SECTIONS { .text 0x100 : { *(.text) } .odd 0x100 : { *(.odd) } }\n", &d);
        check(ls != NULL, "parse overlap script");
        if (ls) {
            sgcc_link_chunk_t ch[2];
            memset(ch, 0, sizeof ch);
            ch[0].name = ".text"; ch[0].size = 8; ch[0].align = 1;
            ch[1].name = ".odd"; ch[1].size = 4; ch[1].align = 1;
            bool ok = sgcc_link_layout(ls, ch, 2, &d);
            check(!ok && strstr(d.msg, "overlap") != NULL, "overlapping sections error");
            sgcc_link_free(ls);
        }
    }
    expect_error("SECTIONS { .text 0x100 : { *(.text) } \n", "expected", "syntax error");
    {
        sgcc_diag_t d;
        check(parse("BOGUS(x)\n", &d) == NULL && d.has_error, "unknown keyword error");
    }
    {
        sgcc_diag_t d;
        sgcc_link_script_t *ls = parse(
            "SECTIONS { .text 0x100 : { *(.text) __x = (; } }\n", &d);
        check(ls == NULL && d.has_error, "bad expression error");
    }
}

int main(void) {
    test_layout();
    test_errors();
    printf("test_link_unit: %d OK, %d NG\n", g_ok, g_ng);
    return g_ng == 0 ? 0 : 1;
}
