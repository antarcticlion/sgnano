// sgcc.h — sgnano 自前 C99 コンパイラ共通定義・ターゲット抽象化口 (MIT License)
// 2026-12-14
#ifndef SGCC_H
#define SGCC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// ---- 診断情報 ----
typedef struct {
    bool has_error;
    char msg[256];
} sgcc_diag_t;

void sgcc_error(sgcc_diag_t *d, const char *file, int line, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

// ---- コンパイルオプション ----
#define SGCC_MAX_INCS 16
#define SGCC_MAX_DEFS 32

typedef struct {
    const char *target_name;
    const char *out_path;
    const char *app_name;
    const char *cpu_name; // x86 の世代（8086 / 186 / 286）
    const char *fpu_name; // x86 の FPU（none / 8087 / 287）
    const char *inc_dirs[SGCC_MAX_INCS];
    int n_incs;
    const char *defines[SGCC_MAX_DEFS];
    int n_defs;
    const char *linker_script; // -T <script>
    const char *map_path;      // -Map <file>
    const char *disasm_out;    // --disasm-out <file>（リンク時の全体逆アセンブリ）
    bool preprocess_only; // -E
    bool emit_asm_only;   // -S
    bool emit_object;     // -c（ELF オブジェクト）
    bool disasm_mode;     // -d / --disasm
} sgcc_opts_t;

// ---- 前方宣言 ----
typedef struct sgcc_target sgcc_target_t;
typedef struct sgcc_type sgcc_type_t;
typedef struct sgcc_member sgcc_member_t;
typedef struct sgcc_node sgcc_node_t;
typedef struct sgcc_obj sgcc_obj_t;
typedef struct sgcc_unit sgcc_unit_t;

// ---- ターゲット抽象化インターフェース（他アーキテクチャへの差し替え口）----
struct sgcc_target {
    const char *name;
    const char *desc;
    int ptr_size;
    int ptr_align;
    int long_size;
    int long_align;
    int int_size; // 0 なら 4
    int int_align; // 0 なら int_size
    int double_align;
    bool is_little_endian;
    bool char_is_unsigned;
    const char *out_ext; // 既定の出力の拡張子（".sgx" など）
    const char *const *predef_macros;
    bool (*emit_file)(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                      const char *out_path, sgcc_diag_t *diag);
    bool (*emit_asm)(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                     FILE *out, sgcc_diag_t *diag);
    // ELF オブジェクト生成（-c とリンク時の実行時オブジェクト用）。対応しない
    // ターゲットは NULL。成功時は malloc したバイト列を *out に返す。
    bool (*build_object)(const sgcc_unit_t *unit, const sgcc_opts_t *opts,
                         uint8_t **out, uint32_t *out_len,
                         sgcc_diag_t *diag);
};

extern const sgcc_target_t g_sgcc_target_m33;
extern const sgcc_target_t g_sgcc_target_x86;
extern const sgcc_target_t g_sgcc_target_6502;
extern const sgcc_target_t g_sgcc_target_z80;
extern const sgcc_target_t g_sgcc_target_68000;
extern const sgcc_target_t g_sgcc_target_68000_os9;
extern const sgcc_target_t g_sgcc_target_68000_human;
extern const sgcc_target_t g_sgcc_target_68000_cpm;

void sgcc_targets_init(void);
void sgcc_target_register(const sgcc_target_t *t);
const sgcc_target_t *sgcc_target_find(const char *name);
const sgcc_target_t *sgcc_target_default(void);
int sgcc_target_count(void);
const sgcc_target_t *sgcc_target_get(int idx);

// ---- C99 型システム ----
typedef enum {
    TY_VOID = 0,
    TY_BOOL,
    TY_CHAR,
    TY_SHORT,
    TY_INT,
    TY_LONG,
    TY_LLONG,
    TY_FLOAT,
    TY_DOUBLE,
    TY_PTR,
    TY_ARRAY,
    TY_FUNC,
    TY_STRUCT,
    TY_UNION,
    TY_ENUM,
    TY_COMPLEX
} sgcc_ty_kind_t;

struct sgcc_member {
    sgcc_member_t *next;
    char *name;
    sgcc_type_t *ty;
    int offset;
    int bit_width;  // ビットフィールドの幅（1 以上）。0 ならふつうのメンバー
    int bit_offset; // 記憶単位の中のビット位置（LSB から、0〜7）
    bool anon_flat; // 匿名 struct/union からフラット展開したメンバー
};

struct sgcc_type {
    sgcc_ty_kind_t kind;
    int size;
    int align;
    bool is_unsigned;
    sgcc_type_t *base;    // PTR / ARRAY の基底型
    int array_len;        // ARRAY の要素数
    sgcc_type_t *ret_ty;  // FUNC の戻り値型
    sgcc_type_t *params;  // FUNC の仮引数型リスト (next で連結)
    sgcc_member_t *members; // STRUCT / UNION のメンバリスト
    // FUNC の仮引数の型（2026-12-14、倍精度 double の引数を AAPCS で渡すため。呼び出し側が型を変換する）
    sgcc_type_t **param_tys;
    int n_params;
    bool is_variadic;
    bool has_proto; // 仮引数の並びを読んだ（`()` だけの古い形は false）
    bool is_incomplete;
    bool is_vla;              // 可変長配列（C99 6.7.5.2）
    sgcc_node_t *vla_size_expr; // この配列型の大きさ（バイト）を求める式
    sgcc_type_t *next;
};

// ---- プリプロセッサ ----
char *sgcc_preprocess_file(const char *path, const sgcc_opts_t *opts,
                           const sgcc_target_t *tgt, sgcc_diag_t *diag);
char *sgcc_preprocess_string(const char *src, const char *filename,
                             const sgcc_opts_t *opts, const sgcc_target_t *tgt,
                             sgcc_diag_t *diag);

// ---- 字句解析器 ----
typedef enum {
    TK_EOF = 0,
    TK_IDENT,
    TK_NUM,
    TK_STR,
    TK_PUNCT,
    TK_KW,
    TK_ATTR // __attribute__((section("..."))) の節名（str）を運ぶ
} sgcc_tok_kind_t;

typedef struct sgcc_tok sgcc_tok_t;
struct sgcc_tok {
    sgcc_tok_kind_t kind;
    sgcc_tok_t *next;
    const char *loc;
    int len;
    int64_t ival;
    double fval;
    bool is_float;
    bool is_f32;    // 浮動小数点の定数に f / F が付いた（float 型）
    bool is_unsigned;
    bool is_long;   // L / LL の接尾辞がある
    bool is_llong;  // 64 ビットの整数リテラル（long long / 値が 32 ビットを超える）
    char *str;      // TK_STR のエスケープ展開済みデータ
    int str_len;    // 終端 '\0' を含む長さ（ワイド文字列は要素の数）
    bool is_wide;   // L"..." / L'...'（2026-12-16、C99 6.4.4.4 / 6.4.5）
    uint32_t *wstr; // ワイド文字列の要素（str_len 個、終端 0 を含む）
    bool is_dec;    // 10 進の整数定数（型の決め方が 8 進・16 進と違う。C99 6.4.4.1）
    bool is_imag;   // 1.0i のような虚数定数（C99 の complex 用の拡張）
    int line;
    const char *file;
};

sgcc_tok_t *sgcc_tokenize(const char *src, const char *filename, sgcc_diag_t *diag);
void sgcc_fold_ucn(char *src); // 識別子の \uXXXX / \UXXXXXXXX を UTF-8 に直す（その場で縮める）
void sgcc_free_tokens(sgcc_tok_t *tok);
bool sgcc_tok_eq(const sgcc_tok_t *t, const char *s);

// ---- AST & 記号表 ----
typedef enum {
    ND_NUM = 0,
    ND_STR,
    ND_VAR,
    ND_ADD,
    ND_SUB,
    ND_MUL,
    ND_DIV,
    ND_MOD,
    ND_BITAND,
    ND_BITOR,
    ND_BITXOR,
    ND_SHL,
    ND_SHR,
    ND_EQ,
    ND_NE,
    ND_LT,
    ND_LE,
    ND_LOGAND,
    ND_LOGOR,
    ND_NEG,
    ND_BITNOT,
    ND_LOGNOT,
    ND_ADDR,
    ND_DEREF,
    ND_MEMBER,
    ND_CPART,   // complex の実部 (ival=0) / 虚部 (ival=1)
    ND_ASSIGN,
    ND_COMMA,
    ND_COND,
    ND_CAST,
    ND_CALL,
    ND_STMT_EXPR,
    ND_EXPR_STMT,
    ND_BLOCK,
    ND_IF,
    ND_WHILE,
    ND_DO,
    ND_FOR,
    ND_SWITCH,
    ND_CASE,
    ND_DEFAULT,
    ND_GOTO,
    ND_LABEL,
    ND_RETURN,
    ND_BREAK,
    ND_CONTINUE,
    ND_ASM      // インラインアセンブリ（asm_text にアセンブリ文字列）
} sgcc_node_kind_t;

typedef struct sgcc_greloc {
    struct sgcc_greloc *next;
    int offset;       // init_data 内のオフセット
    char *sym_name;   // 参照先シンボル名
    int64_t addend;
} sgcc_greloc_t;

struct sgcc_obj {
    sgcc_obj_t *next;
    char *name;
    sgcc_type_t *ty;
    bool is_local;
    bool is_func;
    bool is_defined;
    bool is_static;
    bool is_extern;
    bool is_soft_rt; // 組み込み実行時ソース由来（Z80/6502 ではバイトコードにする）
    int offset;          // ローカル変数: フレームオフセット
    sgcc_node_t *vla_size_expr; // VLA 変数の sizeof 用（宣言時に取った大きさの変数）
    // グローバル初期値 / 文字列リテラル
    uint8_t *init_data;
    int init_len;
    sgcc_greloc_t *init_relocs;
    int64_t init_ival;
    bool has_init;
    // 関数本体
    sgcc_obj_t *params;
    sgcc_obj_t *locals;
    sgcc_node_t *body;
    int stack_size;
    // コード生成用（バックエンドが埋める）
    uint32_t sym_addr;
    char *section; // __attribute__((section("..."))) の入力セクション名（NULL なら既定）
};

struct sgcc_node {
    sgcc_node_kind_t kind;
    sgcc_node_t *next;
    sgcc_node_t *alloc_next;
    sgcc_type_t *ty;
    int line;

    sgcc_node_t *lhs;
    sgcc_node_t *rhs;

    // if / while / do / for / cond
    sgcc_node_t *cond;
    sgcc_node_t *then_br;
    sgcc_node_t *else_br;
    sgcc_node_t *init;
    sgcc_node_t *inc;

    // block / call / switch / goto
    sgcc_node_t *body;
    sgcc_node_t *args;
    char *func_name;
    char *label_name;
    char *asm_text; // ND_ASM のテキスト
    sgcc_member_t *member;
    sgcc_node_t *case_next;
    sgcc_node_t *default_case;

    // var / num / str
    sgcc_obj_t *var;
    int64_t ival;
    double fval;
    sgcc_obj_t *ret_var; // M33 以外のソフト浮動小数点/64 ビット戻り値用の隠し局所
};

struct sgcc_unit {
    const sgcc_target_t *target;
    sgcc_obj_t *globals; // 関数 + グローバル変数 + 文字列リテラル
    sgcc_type_t *all_types;
    sgcc_node_t *all_nodes;
    int str_id;          // 字句・隠し名の連番（実行時ソースを後から足しても衝突させない）
    // リンク時の実行時オブジェクト用: 残す関数の入口名（NULL なら通常の到達性）
    const char *const *reach_roots;
    int n_reach_roots;
};

// ---- 型ヘルパ (sgcc_type.c) ----
sgcc_type_t *sgcc_ty_void(sgcc_unit_t *u);
sgcc_type_t *sgcc_ty_bool(sgcc_unit_t *u);
sgcc_type_t *sgcc_ty_char(sgcc_unit_t *u, bool is_unsigned);
sgcc_type_t *sgcc_ty_short(sgcc_unit_t *u, bool is_unsigned);
sgcc_type_t *sgcc_ty_int(sgcc_unit_t *u, bool is_unsigned);
sgcc_type_t *sgcc_ty_long(sgcc_unit_t *u, bool is_unsigned);
sgcc_type_t *sgcc_ty_llong(sgcc_unit_t *u, bool is_unsigned);
sgcc_type_t *sgcc_ty_float(sgcc_unit_t *u);
sgcc_type_t *sgcc_ty_double(sgcc_unit_t *u);
sgcc_type_t *sgcc_ty_complex(sgcc_unit_t *u, sgcc_type_t *elem);
sgcc_type_t *sgcc_ty_ptr(sgcc_unit_t *u, sgcc_type_t *base);
sgcc_type_t *sgcc_ty_array(sgcc_unit_t *u, sgcc_type_t *base, int len);
sgcc_type_t *sgcc_ty_func(sgcc_unit_t *u, sgcc_type_t *ret);
uint32_t sgcc_f64_to_f32_bits(double v);
double sgcc_f32_bits_to_f64(uint32_t f);
double sgcc_round_f32(double v);
sgcc_type_t *sgcc_ty_struct(sgcc_unit_t *u, bool is_union);
bool sgcc_ty_is_int(const sgcc_type_t *t);
bool sgcc_ty_is_float(const sgcc_type_t *t);
bool sgcc_ty_is_complex(const sgcc_type_t *t);
bool sgcc_ty_is_ptr_like(const sgcc_type_t *t);
void sgcc_add_type(sgcc_unit_t *u, sgcc_node_t *node);

// ---- パーサ (sgcc_parse.c) ----
sgcc_unit_t *sgcc_parse(sgcc_tok_t *tok, const sgcc_target_t *tgt, sgcc_diag_t *diag);
bool sgcc_parse_add_source(sgcc_unit_t *u, const char *src, const char *filename,
                           const sgcc_opts_t *opts, sgcc_diag_t *diag);
void sgcc_free_unit(sgcc_unit_t *u);

// ---- ソフト浮動小数点・64 ビット・複素数の下ろし (sgcc_soft.c) ----
void sgcc_soft_prepare(sgcc_unit_t *u, const sgcc_opts_t *opts, sgcc_diag_t *diag);
// リンク時に実行時（base + 必要なら math / stdio）だけのユニットを作る
bool sgcc_soft_build_runtime(sgcc_unit_t *u, const sgcc_opts_t *opts,
                             bool need_math, bool need_stdio,
                             sgcc_diag_t *diag);

// ---- Z80/6502 向け小型バイトコード実行時 ----
typedef struct {
    uint32_t off;      // バイトコード画像内の 16 ビット番地の位置
    const char *sym;   // 解決する記号
    int32_t addend;
} sgcc_vm_fixup_t;
typedef struct {
    const char *name;
    const char *sym;   // 説明代置きの記号名（__sgcc_vmd_...）
    uint32_t desc_off; // 画像内の説明代置きの位置
    uint32_t code_off, code_size;
    uint32_t frame_off;
    uint32_t frame_size;
    int nparams, variadic, ret_size;
    unsigned char param_sizes[16];
} sgcc_vm_desc_t;
typedef struct sgcc_vm {
    const unsigned char *code;
    uint32_t code_size;
    sgcc_vm_fixup_t *fixups;
    int nfixups;
    sgcc_vm_desc_t *descs;
    int ndescs;
    uint32_t bss_size;
} sgcc_vm_t;
sgcc_vm_t *sgcc_vm_build(sgcc_unit_t *u, const char *const *reach, int nreach,
                         sgcc_diag_t *diag);
void sgcc_vm_free(sgcc_vm_t *vm);
bool sgcc_vm_is_func(const sgcc_obj_t *g);
bool sgcc_vm_is_interp(const sgcc_obj_t *g);

// ---- 組み込みターゲット登録 ----
extern const sgcc_target_t g_sgcc_target_m33;

#endif
