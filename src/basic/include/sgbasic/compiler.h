/*
 * compiler.h - tokenizer, program storage and register-bytecode compiler
 */
#ifndef SGBASIC_COMPILER_H
#define SGBASIC_COMPILER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sgbasic/vm.h"

/* Program lines are kept as source text, normalized by line_normalize()
 * (upper case outside strings, REM and DATA).  Until R02 they were crunched
 * to one-byte tokens; R03 parses the text with flex and bison. */
#define SGB_SOURCE_LINES 1

typedef enum {
    PLATFORM_NONE = 0,
    PLATFORM_FILES = 1,
    PLATFORM_KILL,
    PLATFORM_NAME,
    PLATFORM_MKDIR,
    PLATFORM_RMDIR,
    PLATFORM_CHDIR,
    PLATFORM_SHELL,
    PLATFORM_SYSTEM,
    PLATFORM_CLS,
    PLATFORM_LOCATE,
    PLATFORM_COLOR,
    PLATFORM_WIDTH,
    PLATFORM_BEEP,
    PLATFORM_SOUND,
    PLATFORM_PLAY,
    PLATFORM_OUT,
    PLATFORM_SCREEN,
    PLATFORM_ENVIRON,
    PLATFORM_ENVIRONS,
    PLATFORM_LPRINT,
    PLATFORM_LLIST,
    PLATFORM_DATE,
    PLATFORM_TIME,
    PLATFORM_TIMER,
    PLATFORM_CSRLIN,
    PLATFORM_LPOS,
    PLATFORM_INP,
    PLATFORM_STICK,
    PLATFORM_STRIG,
    PLATFORM_PEN,
    PLATFORM_VARPTR,
    PLATFORM_VARPTRS,
    PLATFORM_VARTYPE,
    PLATFORM_ISEMPTY,
    PLATFORM_ISNULL,
    PLATFORM_TYPENAME,
    PLATFORM_CVAR,
    PLATFORM_DEFVAR,
    PLATFORM_EMPTY,
    PLATFORM_AUTO,
    PLATFORM_RENUM,
    PLATFORM_DELETE,
    PLATFORM_EDIT,
    PLATFORM_MERGE,
    PLATFORM_CHAIN,
    PLATFORM_COMMON,
    PLATFORM_PSET,
    PLATFORM_PGET,
    PLATFORM_RGB,
    PLATFORM_ATTR,
    PLATFORM_COUNT
} PlatformWord;

typedef struct {
    uint16_t number;        /* internal execution order */
    uint16_t source_number; /* user line number, 0 if unnumbered */
    char label[BASIC_MAX_NAME + 1];
    byte *text; /* normalized source, NUL terminated */
    size_t len;
} BLine;

typedef struct {
    char name[BASIC_MAX_NAME + 1];
    uint16_t number;
} Label;

typedef struct {
    BLine *lines;
    int nlines, lcap;
    Label *labels;
    int nlabels, lblcap;
} Program;

/* frontend.c */
void line_normalize(const char *in, size_t len, byte **out, size_t *outlen);
byte *line_renumber(const byte *text, size_t len, const int (*map)[2], int nmap,
                    size_t *outlen);
void ast_forget(void);

/* program.c */
Program *program_new(void);
void program_free(Program *p);
int prog_line_index_exact(const Program *p, uint16_t number);
int prog_line_index_internal(const Program *p, uint16_t number);
void prog_insert(Program *p, uint16_t number, const byte *text, size_t len);
void prog_append(Program *p, uint16_t number, uint16_t source_number,
                 const char *label, const byte *text, size_t len);
bool prog_delete(Program *p, uint16_t number);
void prog_delete_range(Program *p, int start, int end);
void prog_renumber(Program *p, int new_start, int old_start, int inc);
void prog_replace_text(Program *p, int idx, const byte *text, size_t len);
void prog_clear(Program *p);
void labels_clear(Program *p);
void label_set(Program *p, const char *name, uint16_t number);
int label_find(Program *p, const char *name);
void labels_rebuild(Program *p);
void prog_list(Program *p, VM *vm, int start, int end);
bool prog_save_ascii(Program *p, SgTarget *target, const char *path);
bool prog_load_ascii(Program *p, SgTarget *target, const char *path);
bool prog_merge_ascii(Program *p, SgTarget *target, const char *path);

/* compiler.c */
Code *compiler_compile(Program *p, VM *vm);
Code *compiler_compile_direct(const byte *text, size_t len, VM *vm);
Code *compiler_compile_line(const byte *text, size_t len, uint16_t line,
                            VM *vm);

/* compiler_host.c */
typedef struct {
    Program *program;
    VM *vm;
    bool from_bytecode;
} CompilerHost;

void compiler_install_host(VM *vm, CompilerHost *host);
bool compiler_load_program(CompilerHost *h, const char *path);
bool compiler_load_and_set(CompilerHost *h, const char *path);
bool compiler_compile_and_set(CompilerHost *h);
void compiler_clear_program(CompilerHost *h);

/* commands.c */
int compiler_try_command(Program *p, VM *vm, const char *rawline);

/* general bytecode I/O */
bool code_write_file(const Code *code, SgTarget *target, const char *path,
                     char *err, size_t errcap);
Code *code_read_file(SgTarget *target, const char *path, char *err,
                     size_t errcap);
bool code_file_magic(SgTarget *target, const char *path);

#endif
