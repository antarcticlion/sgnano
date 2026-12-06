/*
 * vm.h - SG BASIC register virtual machine, bytecode and values
 *
 * The compiler emits a register-oriented bytecode.  Instructions name up to
 * three registers plus a small immediate/index operand.  Variables, arrays
 * and constants live in separate indexed tables, so the VM never walks BASIC
 * source text at run time.
 */
#ifndef SGBASIC_VM_H
#define SGBASIC_VM_H

#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "sgbasic/target.h"

typedef uint8_t byte;

#define BASIC_WIDTH 72
#define BASIC_MAX_STR 255
#define BASIC_MAX_DIMS 60
#define BASIC_MAX_NAME 40
#define BASIC_MAX_LINENO 65529
#define BASIC_MAX_FILES 16
#define BASIC_MAX_FIELDS 32
#define BASIC_MAX_RECORD 255
#define BASIC_MAX_FN_DEPTH 32
#define BASIC_HEADER_SIZE 32
#define BASIC_BC_VERSION 1

/* ---------------------------------------------------------------- errors */

typedef enum {
    ERR_NF = 1,
    ERR_SN,
    ERR_RG,
    ERR_OD,
    ERR_FC,
    ERR_OV,
    ERR_OM,
    ERR_US,
    ERR_BS,
    ERR_DD,
    ERR_DV0,
    ERR_ID,
    ERR_TM,
    ERR_LS,
    ERR_ST,
    ERR_CN,
    ERR_UF,
    ERR_WH,
    ERR_WE,
    ERR_UL,
    ERR_NR,
    ERR_RW
} ErrCode;

/* ---------------------------------------------------------------- values */

typedef enum {
    VT_FLOAT = 0,
    VT_STRING = 1,
    VT_INT = 2,
    VT_DOUBLE = 3,
    VT_EMPTY = 4,
    VT_NULL = 5,
    VT_VARIANT = 6,
    VT_OBJECT = 7
} VarType;

/* A value is 24 bytes (sgnano, 2026-11-01; it used to carry a 256-byte inline
 * string buffer, so every copy moved ~280 bytes).  Strings live in the string
 * heap (strheap.c): immutable, shared by copies, NUL-terminated, at most
 * BASIC_MAX_STR bytes.  s is never NULL ("" for non-strings).  Unreferenced
 * strings are reclaimed by a mark-and-sweep at instruction boundaries. */
typedef struct {
    double num;
    const char *s;
    VarType type;
    int len;
    int obj; /* object handle, 0 = Nothing */
} Value;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    VarType type;
    int type_id;
    Value v;
} Var;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    VarType type;
    int type_id;
    int base;
    int ndims;
    uint16_t dims[BASIC_MAX_DIMS];
    size_t total;
    Value *v;
} Array;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    VarType type;
} DeclType;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    VarType type;
} CommonVar;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    int offset;
    int length;
} BasicField;

typedef struct {
    bool open;
    SgFile *fp;
    int mode; /* 0 random, 1 input, 2 output, 3 append */
    int record_len;
    long record;
    bool partial;
    int col;
    unsigned char buf[BASIC_MAX_RECORD + 1];
    BasicField fields[BASIC_MAX_FIELDS];
    int nfields;
} BasicFile;

/* --------------------------------------------------------------- bytecode */

typedef enum {
    OP_HALT = 0,
    OP_NOP,
    OP_LOADK,
    OP_LOADVAR,
    OP_STOREVAR,
    OP_DECLARE,
    OP_DEF_TYPE,
    OP_MOV,
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_IDIV,
    OP_MOD,
    OP_POW,
    OP_AND,
    OP_OR,
    OP_XOR,
    OP_EQV,
    OP_IMP,
    OP_NEG,
    OP_NOT,
    OP_EQ,
    OP_NE,
    OP_LT,
    OP_LE,
    OP_GT,
    OP_GE,
    OP_JMP,
    OP_JZ,
    OP_JNZ,
    OP_CALL,
    OP_CALL_USER,
    OP_RET_VALUE,
    OP_ARRAY_GET,
    OP_ARRAY_SET,
    OP_DIM,
    OP_ERASE,
    OP_OPTION,
    OP_VARPTR,
    OP_NEWOBJ,
    OP_GETFIELD,
    OP_SETFIELD,
    OP_CALL_PROC,
    OP_CALL_METHOD,
    OP_SETRET,
    OP_PROC_EXIT,
    OP_REDIM,
    OP_LBOUND,
    OP_UBOUND,
    OP_PRINT_BEGIN,
    OP_PRINT_ITEM,
    OP_PRINT_END,
    OP_INPUT,
    OP_READ,
    OP_RESTORE,
    OP_FOR,
    OP_NEXT,
    OP_GOSUB,
    OP_RETURN,
    OP_ON,
    OP_END,
    OP_STOP,
    OP_CONT,
    OP_ON_ERROR,
    OP_RESUME,
    OP_ERROR,
    OP_DEF_FN,
    OP_COMMON,
    OP_OPEN,
    OP_CLOSE,
    OP_CLOSE_ALL,
    OP_FIELD_BEGIN,
    OP_FIELD_ADD,
    OP_FIELD_END,
    OP_LSET,
    OP_PUT,
    OP_GET,
    OP_SWAP,
    OP_RUN_FILE,
    OP_RUN_LINE,
    OP_LOAD,
    OP_SAVE,
    OP_LIST,
    OP_NEW,
    OP_CHAIN,
    OP_POKE,
    OP_WAIT,
    OP_NULL,
    OP_RANDOMIZE,
    OP_TRON,
    OP_TROFF,
    OP_CLEAR,
    OP_FILES,
    OP_KILL,
    OP_NAME,
    OP_MKDIR,
    OP_RMDIR,
    OP_CHDIR,
    OP_SHELL,
    OP_SYSTEM,
    OP_CLS,
    OP_LOCATE,
    OP_COLOR,
    OP_WIDTH,
    OP_BEEP,
    OP_SOUND,
    OP_PLAY,
    OP_OUT,
    OP_SCREEN,
    OP_ENVIRON,
    OP_PSET,
    OP_TEXTATTR,
    OP_MACHINE,
    OP_SOUNDOBJ,
    OP_SOCKETOBJ,
    OP_LPRINT,
    OP_LLIST,
    OP_SHEETOBJ /* 2026-11-15: the Sheet object (spreadsheet macros). Added last so older .sgb keep their opcodes */
} Opcode;

/* OP_PRINT_ITEM item kinds */
enum { PRINT_VALUE = 0, PRINT_COMMA, PRINT_SEMI, PRINT_TAB, PRINT_SPC };

/* OP_PRINT_BEGIN modes */
enum {
    PRINT_MODE_NORMAL = 0,
    PRINT_MODE_WRITE,
    PRINT_MODE_USING,
    PRINT_MODE_LPRINT
};

/* OP_INPUT modes */
enum {
    INPUT_MODE_NORMAL = 0,
    INPUT_MODE_LINE,
    INPUT_MODE_FILE,
    INPUT_MODE_FILE_LINE
};

/* Binary operations (OP_ADD .. OP_GE): imm = -1, or these flags when an
 * operand was folded in; then a / b is a symbol (VAR) or constant (CONST)
 * index instead of a register (sgnano, 2026-11-01). */
enum {
    BOP_A_VAR = 1,
    BOP_A_CONST = 2,
    BOP_B_VAR = 4,
    BOP_B_CONST = 8,
    BOP_D_VAR = 16
}; /* the result goes to variable dst (a symbol), as STOREVAR would */

typedef struct {
    uint16_t op;
    uint16_t line; /* internal line number for BREAK/ERL */
    int32_t dst;
    int32_t a, b;
    int32_t imm;
} Instr;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    int16_t explicit_type; /* -1 = use DEF/suffix rules */
    int16_t type_id;       /* user Type/Class id, 0 = primitive */
    bool is_array;
} Sym;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    int param_sym;
    Instr *code;
    int ncode;
    int max_regs;
} FnDef;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    VarType type;
    int type_id;
} FieldDef;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    int proc;
} MethodDef;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    bool is_class;
    int nfields;
    FieldDef *fields;
    int nmethods;
    MethodDef *methods;
    int init_proc; /* -1 if none */
} TypeDef;

typedef struct {
    int sym;
    bool byref;
} ParamDef;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    bool is_function;
    int owner_type; /* -1 for a module procedure */
    int me_sym;     /* -1 if not a method */
    int nparams;
    ParamDef params[8];
    VarType ret_type;
    int ret_type_id;
    Instr *code;
    int ncode;
    int max_regs;
} ProcDef;

typedef struct {
    int kind; /* 0 = value, 1 = lvalue */
    int reg;
    int lv;
} CallArg;

typedef struct {
    int nargs;
    int arg_start;
    int obj_reg;
    int name_const;
    int proc;
} CallSpec;

typedef struct {
    uint16_t source;
    uint16_t internal;
    int32_t pc;
} LineMap;

typedef struct {
    char text[BASIC_MAX_STR + 1];
    bool quoted;
    uint16_t line;
} DataEntry;

typedef struct {
    int32_t sym;
    int32_t nidx;
    int32_t idxbase; /* consecutive index registers */
    int32_t obj_reg; /* >=0: field access */
    int32_t field_const;
} LValue;

typedef struct {
    int32_t prompt_const; /* -1 none */
    int32_t file_reg;     /* -1 not a file input */
    int32_t lv_start;
    int32_t nlv;
} InputSpec;

typedef struct {
    int32_t *pc;
    int32_t n;
} TargetList;

typedef struct {
    Instr *ins;
    int nins;
    Value *consts;
    int nconsts;
    Sym *syms;
    int nsyms;
    FnDef *fns;
    int nfns;
    TypeDef *types;
    int ntypes;
    ProcDef *procs;
    int nprocs;
    CallArg *callargs;
    int ncallargs;
    CallSpec *callspecs;
    int ncallspecs;
    int max_regs;

    LineMap *lines;
    int nlines;

    DataEntry *data;
    int ndata;

    LValue *lvalues;
    int nlvalues;

    InputSpec *inputs;
    int ninputs;

    TargetList *targets;
    int ntargets;

    int entry;
    char title[BASIC_MAX_STR + 1];
} Code;

Code *sg_code_new(void);
void sg_code_free(Code *code);

/* ------------------------------------------------------------ built-ins */

typedef enum {
    BI_SGN = 1,
    BI_INT,
    BI_FIX,
    BI_CINT,
    BI_CSNG,
    BI_CDBL,
    BI_ABS,
    BI_USR,
    BI_FRE,
    BI_POS,
    BI_SQR,
    BI_RND,
    BI_LOG,
    BI_EXP,
    BI_COS,
    BI_SIN,
    BI_TAN,
    BI_ATN,
    BI_PEEK,
    BI_LEN,
    BI_STR,
    BI_VAL,
    BI_ASC,
    BI_CHR,
    BI_LEFT,
    BI_RIGHT,
    BI_MID,
    BI_SPACE,
    BI_STRING,
    BI_HEX,
    BI_OCT,
    BI_INSTR,
    BI_INKEY,
    BI_INPUTS,
    BI_EOF,
    BI_LOC,
    BI_LOF,
    BI_CVI,
    BI_CVS,
    BI_CVD,
    BI_MKI,
    BI_MKS,
    BI_MKD,
    BI_ERR,
    BI_ERL,
    BI_DATE,
    BI_TIME,
    BI_TIMER,
    BI_CSRLIN,
    BI_LPOS,
    BI_ENVIRONS,
    BI_COMMAND,
    BI_INP,
    BI_STICK,
    BI_STRIG,
    BI_PEN,
    BI_VARTYPE,
    BI_ISEMPTY,
    BI_ISNULL,
    BI_TYPENAME,
    BI_CVAR,
    BI_RGB,
    BI_COUNT
} BuiltinId;

/* --------------------------------------------------------------- runtime */

#define BASIC_DIRECT_LINE (-1)

typedef struct {
    int kind; /* 0 = FOR, 1 = GOSUB */
    int sym;
    uint16_t line;
    Value limit;
    Value step;
    int body_pc;
    int ret_pc;
} CtrlFrame;

typedef struct SgObject {
    int type_id;
    int nfields;
    Value *fields;
    void *native; /* built-in class state, e.g. Socket */
} SgObject;

typedef struct {
    bool active;
    int file;
    int mode;
    int col;
    bool first;
    bool trailing_sep;
    SgFile *fp;
    bool own_fp;
    char using_fmt[BASIC_MAX_STR + 1];
    int using_len;
} PrintState;

typedef struct {
    Instr *ins;
    int nins;
    int pc;
    int base;
    int ret_pc;
    int ret_dst;
    uint16_t ret_line;
    int param_sym;
    Value old_param;
    bool has_param;
    int nparams;
    int param_syms[8];
    Value param_old[8];
    int param_lv[8];
    int param_argbase[8];
    LValue param_lvalue[8];
    int me_sym;
    Value me_old;
    bool has_me;
    Value ret_value;
    bool is_sub;
} ExecCtx;

typedef struct VM VM;

typedef struct {
    void *ctx;
    bool (*load_replace)(void *ctx, const char *path);
    bool (*save)(void *ctx, const char *path);
    bool (*merge)(void *ctx, const char *path);
    void (*list)(void *ctx, int start, int end);
    bool (*delete_range)(void *ctx, int start, int end);
    bool (*new_program)(void *ctx);
} VMHost;

struct VM {
    Value
        arg_tmp; /* scratch for builtin-class arguments read from an lvalue (was a function-static) */
    SgTarget *target;

    /* code and registers */
    Code *code;
    int pc;
    Code **owned;
    int nowned, ocap;
    Value *regs;
    int reg_cap;
    int reg_top;
    ExecCtx *ctx;
    int nctx, ctxcap;
    int stmt_pc;
    int stmt_hint; /* pc of the line's first instruction in its context; stmt_pc < 0 = not looked up yet */
    uint16_t stmt_line;

    /* variables, arrays, declarations, common variables */
    Var *vars;
    int nvars, vcap;
    Array *arrays;
    int narrays, acap;
    DeclType *decls;
    int ndecls, dcap;
    CommonVar *common;
    int ncommon, ccap;
    struct SgObject **objects;
    int nobjs, objcap;
    int machine_obj;
    int sound_obj;
    int socket_obj;
    int sheet_obj;
    bool sound_opened;
    int sound_master;
    bool pcm_opened;
    unsigned pcm_rate;
    unsigned pcm_channels;
    void *sound_pcm[8];
    uint32_t sound_pcm_len[8];
    char sound_error[160];

    /* user-defined functions at run time */
    struct {
        char name[BASIC_MAX_NAME + 1];
        int fn;
    } *fnrt;
    int nfnrt, fnrtcap;

    /* control stack */
    CtrlFrame *frames;
    int sp, stkcap;

    BasicFile files[BASIC_MAX_FILES];
    byte mem[65536];

    /* DATA/READ */
    int data_cursor;
    uint16_t data_line;

    /* error handling */
    jmp_buf error_jmp;
    jmp_buf run_jmp;
    bool in_run;
    bool trap_active;
    bool handling_error;
    int trap_pc;
    int error_resume_pc;
    uint16_t error_resume_line;
    int errcode;
    uint16_t err_line;
    bool err_has_line;

    /* CONT */
    bool cont_valid;
    int cont_pc;
    uint16_t cont_line;
    Code *cont_code;

    /* output state */
    int out_col;
    int width;
    bool interactive;
    bool quiet;
    bool long_errors;
    bool trace;
    int nulls;
    bool normal_end;

    int array_base;
    VarType def_type[26];
    /* Per-symbol cache of the variable index, array index and type (sgnano,
     * 2026-11-01: every variable access looked them up by name).  Dropped when
     * sym_gen changes (declarations, DEFxxx, CLEAR, ERASE, ...) or the code does. */
    unsigned sym_gen, symc_gen;
    const void *symc_code;
    int symc_n;
    int *symc_var, *symc_arr;
    signed char *symc_type;
    uint32_t rnd_state;
    double rnd_last;
    int expr_depth;
    int fn_depth;

    PrintState print;
    SgFile *redirect;
    int field_file; /* active FIELD statement file */

    VMHost host;
    char last_error[128];
};

#ifdef SGB_MULTI_INST
volatile sig_atomic_t *sgb_interrupt_ptr(void);
void sgb_interrupt_reset(void);
#define basic_interrupt (*sgb_interrupt_ptr())
#else
extern volatile sig_atomic_t basic_interrupt;
#endif

/* value.c */
double num_round(double x);

/* MBF single precision: keep 32 significant bits, rounding the guard bit up
 * (num_round in value.c, inline for the hot paths).  x must be finite and
 * within the MBF range; tiny values go to zero like num_round. */
static inline double num_round_inline(double x) {
    union {
        double d;
        uint64_t u;
    } c = {x};
    if (((c.u << 1) == 0))
        return 0.0; /* +-0 -> +0, as num_round */
    uint64_t e = (((c.u >> 52) & 0x7FFu));
    if ((e <
         0x37Fu)) /* |x| < 2^-128 (also 0): num_round's MBF_MIN cut, give +-0 */
        return (((c.u >> 63) ? -0.0 : 0.0));
    c.u = (((c.u + (UINT64_C(1) << 20)) & (~((UINT64_C(1) << 21) - 1u))));
    return c.d;
}
#define SG_MBF_MAX 1.7014118346046923e38
Value value_num(double n);
Value value_double(double n);
Value value_int(int v);
Value value_empty(void);
Value value_null(void);
Value value_object(int handle);
Value value_str(const char *s, int len);
Value value_str_cstr(const char *s);
Value value_copy(const Value *v);
int vm_stmt_pc(VM *vm);

/* Values are small now and strings are shared, so a copy is a plain copy. */
static inline void value_set(Value *d, const Value *s) {
    *d = (*s);
}

/* ---- the string heap (strheap.c) ---- */
extern const char sg_empty_str[]; /* "" for non-string values */
char *sg_str_new(
    int len); /* room for len bytes + NUL; registered for the collector */
void sg_str_pin(const char *s); /* never collect (compiled constants) */
void sg_str_gc(VM *vm);         /* mark from the VM's roots, free the rest */
void sg_str_free_all(void);     /* at VM shutdown */
void sg_str_forget(void);       /* firmware: a new run with a fresh heap */
#ifdef SGB_MULTI_INST
size_t *sgb_str_since_gc_ptr(void);
#define sg_str_since_gc (*sgb_str_since_gc_ptr())
#else
extern size_t sg_str_since_gc; /* bytes made since the last collection */
#endif
#ifndef SG_STR_GC_BYTES
#define SG_STR_GC_BYTES                                                        \
    (64u *                                                                     \
     1024u) /* collect after this many new string bytes (-DSG_STR_GC_BYTES=0 in tests: every instruction) */
#endif
void num_format_value(const Value *v, char out[static 64]);
void val_parse_string(const char *s, int len, double *out);
bool value_truth(const Value *v);
void value_to_int16(VM *vm, const Value *v, int16_t *out);
const char *error_short(int code);
const char *error_long(int code);

/* vars.c */
void vars_clear(VM *vm);
void arrays_clear(VM *vm);
void decls_clear(VM *vm);
void common_clear(VM *vm);
Var *var_find(VM *vm, const char *name, VarType type);
Var *var_find_or_create(VM *vm, const char *name, VarType type);
Array *array_find(VM *vm, const char *name, VarType type);
Array *array_create(VM *vm, const char *name, VarType type, int ndims,
                    const uint16_t *dims, int base);
Array *array_redim(VM *vm, const char *name, VarType type, int type_id,
                   int ndims, const uint16_t *dims, int base, bool preserve);
void arrays_erase(VM *vm, int index);
void var_declare_type(VM *vm, const char *name, VarType type);
int var_declared_type(VM *vm, const char *name);
void common_add(VM *vm, const char *name, VarType type);
size_t basic_used_memory(VM *vm);

/* vm.c */
void vm_init(VM *vm, SgTarget *target);
void vm_destroy(VM *vm);
void vm_reset_runtime(VM *vm);
void vm_set_code(VM *vm, Code *code);
bool vm_run(VM *vm, bool reset_runtime);
bool vm_run_direct(VM *vm, Code *code);
bool vm_continue(VM *vm);

/* both longjmp to the error handler and never return (noreturn also tells
 * the compiler and cppcheck that the code after them does not run) */
__attribute__((noreturn)) void vm_error(VM *vm, ErrCode code);
__attribute__((noreturn)) void vm_error_at(VM *vm, ErrCode code, uint16_t line);
void vm_putc(VM *vm, int c);
void vm_write(VM *vm, const char *s, size_t len);
void vm_puts(VM *vm, const char *s);
void vm_newline(VM *vm);
void vm_printf(VM *vm, const char *fmt, ...);
void vm_show_error(VM *vm);
void vm_ready(VM *vm);
int vm_getline(VM *vm, char **line, size_t *cap);
int vm_pollkey(VM *vm);
int vm_getkey(VM *vm);

int code_find_pc(const Code *code, uint16_t number);
int code_line_pc_after(const Code *code, uint16_t number);

/* OOP runtime helpers */
SgObject *vm_object_at(VM *vm, int handle);
int vm_object_type(VM *vm, int handle);
const char *vm_type_name(VM *vm, int type_id);
int vm_find_field(VM *vm, int type_id, const char *name);
int vm_find_method(VM *vm, int type_id, const char *name);
int vm_new_object(VM *vm, int type_id);
void vm_objects_clear(VM *vm);
bool vm_is_machine(const VM *vm, int type_id);
bool vm_machine_get(VM *vm, const char *name, Value *out);
bool vm_machine_set(VM *vm, const char *name, const Value *v);
bool vm_machine_call(VM *vm, const char *name, const CallSpec *spec,
                     const ExecCtx *cx, Value *out);
bool vm_is_sound(const VM *vm, int type_id);
bool vm_is_sheet(const VM *vm, int type_id);
bool vm_sheet_get(VM *vm, const char *name, Value *out);
bool vm_sheet_set(VM *vm, const char *name, const Value *v);
bool vm_sheet_call(VM *vm, const char *name, const CallSpec *spec,
                   const ExecCtx *cx, Value *out);
bool vm_sound_get(VM *vm, const char *name, Value *out);
bool vm_sound_set(VM *vm, const char *name, const Value *v);
bool vm_sound_call(VM *vm, const char *name, const CallSpec *spec,
                   const ExecCtx *cx, Value *out);
void vm_sound_clear(VM *vm);
bool vm_is_socket(const VM *vm, int type_id);
bool vm_socket_get(VM *vm, SgObject *obj, const char *name, Value *out);
bool vm_socket_set(VM *vm, SgObject *obj, const char *name, const Value *v);
bool vm_socket_call(VM *vm, SgObject *obj, const char *name,
                    const CallSpec *spec, const ExecCtx *cx, Value *out);
void vm_socket_native_free(VM *vm, SgObject *obj);
VarType vm_symbol_type(VM *vm, const Sym *sym);
Var *vm_symbol_var(VM *vm, int sym_index);
Array *vm_symbol_array(VM *vm, int sym_index, int ndims, bool auto_create);
Value vm_symbol_read(VM *vm, int sym_index);
void vm_symbol_write(VM *vm, int sym_index, const Value *v);
Value vm_lvalue_read(VM *vm, const LValue *lv, int base);
void vm_lvalue_write(VM *vm, const LValue *lv, int base, const Value *v);
size_t vm_lvalue_offset(VM *vm, const LValue *lv, int base, Array **out);

/* builtins.c */
Value vm_builtin(VM *vm, BuiltinId id, Value *args, int argc);
void vm_set_command_line(
    const char *s); // COMMAND$（2026-11-02、シェルの sgbasic の引数）
Value vm_call_user(VM *vm, int fn_index, Value *args, int argc);

/* fileio.c */
void files_close_all(VM *vm);
bool file_open_random(VM *vm, int n, const char *path, int record_len);
bool file_open_sequential(VM *vm, int n, const char *path, int mode);
int file_read_line(VM *vm, int n, char *buf, size_t cap);
bool file_write_text(VM *vm, int n, const char *s, bool newline);
void file_close(VM *vm, int n);
bool file_get_record(VM *vm, int n, long record);
bool file_put_record(VM *vm, int n, long record);
void file_add_field(VM *vm, int n, const char *name, int offset, int len);
BasicField *file_find_field(VM *vm, int n, const char *name);

/* bytecode serialization is part of the compiler library; see compiler.h */

#endif
