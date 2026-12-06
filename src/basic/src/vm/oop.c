/*
 * oop.c - sgnano-independent user Type/Class objects
 */
#include "sgbasic/vm.h"

#include <stdlib.h>
#include <string.h>

static SgObject *object_alloc(VM *vm, int type_id) {
    if ((((!vm->code) || (type_id < 0)) || (type_id >= vm->code->ntypes)))
        vm_error(vm, ERR_SN);
    TypeDef *td = (&vm->code->types[type_id]);
    if ((vm->nobjs >= vm->objcap)) {
        int cap = ((vm->objcap ? (vm->objcap * 2) : 16));
        SgObject **p = realloc(vm->objects, ((size_t)cap * sizeof(*p)));
        if ((!p))
            vm_error(vm, ERR_OM);
        vm->objects = p;
        vm->objcap = cap;
    }
    SgObject *o = calloc(1, sizeof(*o));
    if ((!o))
        vm_error(vm, ERR_OM);
    o->type_id = type_id;
    o->nfields = td->nfields;
    if (td->nfields) {
        o->fields = calloc((size_t)td->nfields, sizeof(Value));
        if ((!o->fields)) {
            free(o);
            vm_error(vm, ERR_OM);
        }
        for (int i = 0; (i < td->nfields); (i++)) {
            const FieldDef *f = (&td->fields[i]);
            if ((f->type == VT_VARIANT))
                o->fields[i] = value_empty();
            else if ((f->type == VT_STRING))
                o->fields[i] = value_str("", 0);
            else if ((f->type == VT_OBJECT))
                o->fields[i] = value_object(0);
            else
                o->fields[i] = value_num(0.0);
        }
    }
    vm->objects[vm->nobjs] = o;
    return o;
}

int vm_new_object(VM *vm, int type_id) {
    object_alloc(vm, type_id);
    return (++vm->nobjs); /* handle = index + 1 */
}

SgObject *vm_object_at(VM *vm, int handle) {
    if (((handle <= 0) || (handle > vm->nobjs)))
        return NULL;
    return vm->objects[(handle - 1)];
}

int vm_object_type(VM *vm, int handle) {
    SgObject *o = vm_object_at(vm, handle);
    return ((o ? o->type_id : -1));
}

const char *vm_type_name(VM *vm, int type_id) {
    if ((((!vm->code) || (type_id < 0)) || (type_id >= vm->code->ntypes)))
        return "Object";
    return vm->code->types[type_id].name;
}

int vm_find_field(VM *vm, int type_id, const char *name) {
    if ((((!vm->code) || (type_id < 0)) || (type_id >= vm->code->ntypes)))
        return -1;
    const TypeDef *td = (&vm->code->types[type_id]);
    for (int i = 0; (i < td->nfields); (i++))
        if ((!strcmp(td->fields[i].name, name)))
            return i;
    return -1;
}

int vm_find_method(VM *vm, int type_id, const char *name) {
    if ((((!vm->code) || (type_id < 0)) || (type_id >= vm->code->ntypes)))
        return -1;
    TypeDef *td = (&vm->code->types[type_id]);
    for (int i = 0; (i < td->nmethods); (i++))
        if ((!strcmp(td->methods[i].name, name)))
            return td->methods[i].proc;
    return -1;
}

void vm_objects_clear(VM *vm) {
    for (int i = 0; (i < vm->nobjs); (i++)) {
        SgObject *o = vm->objects[i];
        if ((!o))
            continue;
        vm_socket_native_free(vm, o);
        free(o->fields);
        free(o);
    }
    free(vm->objects);
    vm->objects = NULL;
    vm->nobjs = 0;
    vm->objcap = 0;
    vm->machine_obj = 0;
    vm->sound_obj = 0;
    vm->socket_obj = 0;
    vm->sheet_obj = 0;
}
