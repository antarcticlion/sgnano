// ホスト試験（scripts/test_ruby.py）: src/ruby/rbcore.c をそのまま使い、ソースをコンパイルして mruby/c で走らせる。
//   host_ruby run  <file.rb|file.mrb>   実行（.rb はコンパイルしてから）
//   host_ruby mrbc <file.rb> <out.mrb>  コンパイルだけ
// ヒープと記号の表は本体と同じく呼び手が渡す（本体では PSRAM）
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rbcore.h"
#include "rbfile.h"
#include "rbmach.h"
void rbm_host_dump(void);
#include "mrubyc.h"

#define HEAP_BYTES (1024u * 1024u)

void mrbc_hal_abort(const char *s) { fprintf(stderr, "abort: %s\n", s ? s : ""); exit(3); }

static uint8_t *read_all(const char *path, uint32_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *p = malloc((size_t)sz + 1);
    if (fread(p, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(p); return NULL; }
    fclose(f); p[sz] = 0; *n = (uint32_t)sz;
    return p;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: host_ruby run|mrbc file [out]\n"); return 2; }
    static uint8_t heap[HEAP_BYTES];
    void *symtab = malloc(rb_core_symtab_bytes());
    rb_core_init(heap, HEAP_BYTES, symtab);
    // ファイル操作（SPEC_rubyfile.md）: クラスを定め、前置きを先に走らせる。いまのフォルダは環境変数 RBFS_HOST_CWD（既定 "A:/"）
    {
        const char *cwd = getenv("RBFS_HOST_CWD");
        if (!rbfile_init(NULL, cwd ? cwd : "A:/")) { fprintf(stderr, "rbfile_init failed\n"); return 2; }
        rbmachine_init(NULL);
        char e2[160] = "";
        uint32_t pl = 0;
        uint8_t *pre = rb_compile(rbfile_prelude, (uint32_t)strlen(rbfile_prelude), &pl, e2, sizeof e2);
        if (!pre) { printf("prelude: %s\n", e2); return 2; }
        if (!rb_run_now(pre, e2, sizeof e2)) { printf("prelude: %s\n", e2); return 2; }
    }
    uint32_t n = 0;
    uint8_t *file = read_all(argv[2], &n);
    if (!file) { fprintf(stderr, "cannot read %s\n", argv[2]); return 2; }
    char err[160] = "";
    const uint8_t *mrb = file;
    if (!rb_is_mrb(file, n)) {
        uint32_t ml = 0;
        mrb = rb_compile((const char *)file, n, &ml, err, sizeof err);
        if (!mrb) { printf("SyntaxError: %s\n", err); return 1; }
        if (!strcmp(argv[1], "mrbc")) {
            FILE *o = fopen(argv[3], "wb"); fwrite(mrb, 1, ml, o); fclose(o);
            return 0;
        }
    }
    if (!rb_load(mrb, err, sizeof err)) { printf("LoadError: %s\n", err); return 1; }
    mrbc_run();
    rbfile_finish();
    rbm_host_dump();
    fflush(stdout);
    uint32_t total, used, fr, frags;
    rb_heap_stat(&total, &used, &fr, &frags);
    fprintf(stderr, "[heap] total %u used %u free %u frags %u\n", total, used, fr, frags);
    return 0;
}
