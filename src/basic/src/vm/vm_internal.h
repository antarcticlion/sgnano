#ifndef SGBASIC_VM_INTERNAL_H
#define SGBASIC_VM_INTERNAL_H

#include "sgbasic/vm.h"

void vm_print_begin(VM *vm, int file_reg, int mode, int fmt_reg, int base);
void vm_print_item(VM *vm, int kind, int reg, int base);
void vm_print_end(VM *vm);
void vm_input_exec(VM *vm, int spec_index, int mode, int base);
void vm_read_exec(VM *vm, int lv_start, int count, int base);
void vm_field_add(VM *vm, int filenum, int len_reg, int lv_index, int base);
void vm_lset(VM *vm, int lv_index, int val_reg, bool right, int base);
void vm_print_spaces(VM *vm, int n);
void vm_print_zone(VM *vm);

#endif
