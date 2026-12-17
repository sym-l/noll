/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "noll_types.h"
const char *noll_type_name(NollType type){
    switch (type){
    case NOLL_TYPE_VOID: return "void";
    case NOLL_TYPE_BOOL: return "bool";
    case NOLL_TYPE_I8: return "i8";
    case NOLL_TYPE_I16: return "i16";
    case NOLL_TYPE_I32: return "i32";
    case NOLL_TYPE_I64: return "i64";
    case NOLL_TYPE_U8: return "u8";
    case NOLL_TYPE_U16: return "u16";
    case NOLL_TYPE_U32: return "u32";
    case NOLL_TYPE_U64: return "u64";
    case NOLL_TYPE_F32: return "f32";
    case NOLL_TYPE_F64: return "f64";
    case NOLL_TYPE_CHAR: return "char";
    default: return "<none>";
    }
}
NollType noll_type_from_name(const char *name, size_t length){
    static const struct { const char *name; NollType type; } types[] = {
        {"void", NOLL_TYPE_VOID}, {"bool", NOLL_TYPE_BOOL},
        {"i8", NOLL_TYPE_I8}, {"i16", NOLL_TYPE_I16},
        {"i32", NOLL_TYPE_I32}, {"i64", NOLL_TYPE_I64},
        {"u8", NOLL_TYPE_U8}, {"u16", NOLL_TYPE_U16},
        {"u32", NOLL_TYPE_U32}, {"u64", NOLL_TYPE_U64},
        {"f32", NOLL_TYPE_F32}, {"f64", NOLL_TYPE_F64},
        {"char", NOLL_TYPE_CHAR}
    };
    if (!name)
        return NOLL_TYPE_INVALID;
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++){
        if (strlen(types[i].name) == length && memcmp(name, types[i].name, length) == 0)
            return types[i].type;
    }
    return NOLL_TYPE_INVALID;
}
int noll_type_is_integer(NollType type){
    switch (type){
    case NOLL_TYPE_I8:
    case NOLL_TYPE_I16:
    case NOLL_TYPE_I32:
    case NOLL_TYPE_I64:
    case NOLL_TYPE_U8:
    case NOLL_TYPE_U16:
    case NOLL_TYPE_U32:
    case NOLL_TYPE_U64:
    case NOLL_TYPE_CHAR:
        return 1;
    default:
        return 0;
    }
}
int noll_type_is_signed(NollType type){
    switch (type){
    case NOLL_TYPE_I8:
    case NOLL_TYPE_I16:
    case NOLL_TYPE_I32:
    case NOLL_TYPE_I64:
    case NOLL_TYPE_CHAR:
        return 1;
    default:
        return 0;
    }
}
int noll_type_is_float(NollType type){
    return type == NOLL_TYPE_F32 || type == NOLL_TYPE_F64;
}
size_t noll_type_size(NollType type){
    switch (type){
    case NOLL_TYPE_VOID: return 0;
    case NOLL_TYPE_BOOL: return 1;
    case NOLL_TYPE_I8:
    case NOLL_TYPE_U8:
    case NOLL_TYPE_CHAR: return 1;
    case NOLL_TYPE_I16:
    case NOLL_TYPE_U16: return 2;
    case NOLL_TYPE_I32:
    case NOLL_TYPE_U32:
    case NOLL_TYPE_F32: return 4;
    case NOLL_TYPE_I64:
    case NOLL_TYPE_U64:
    case NOLL_TYPE_F64: return 8;
    default: return 0;
    }
}
size_t noll_type_alignment(NollType type){
    size_t size = noll_type_size(type);
    return size ? size : 1;
}
int noll_type_lowering_supported(NollType type){
    return type == NOLL_TYPE_I8 || type == NOLL_TYPE_I16 || type == NOLL_TYPE_I32 ||
           type == NOLL_TYPE_I64 || type == NOLL_TYPE_U8 || type == NOLL_TYPE_U16 ||
           type == NOLL_TYPE_U32 || type == NOLL_TYPE_U64 ||
           type == NOLL_TYPE_F64 || type == NOLL_TYPE_BOOL || type == NOLL_TYPE_CHAR;
}
const char *noll_type_status_note(NollType type){
    (void)type;
    return "integer, f64, bool, pointer and array types are lowered; f32 is not supported yet";
}
NollTypeRef noll_type_ref_scalar(NollType type){
    NollTypeRef ref;
    memset(&ref, 0, sizeof(ref));
    ref.kind = NOLL_TYPE_REF_SCALAR;
    ref.scalar = type;
    ref.nominal_id = -1;
    ref.pointee_nominal = -1;
    ref.elem_nominal = -1;
    return ref;
}
NollTypeRef noll_type_ref_pointer(NollType pointee, int pointee_const){
    NollTypeRef ref;
    memset(&ref, 0, sizeof(ref));
    ref.kind = NOLL_TYPE_REF_POINTER;
    ref.scalar = pointee;
    ref.pointee_const = pointee_const ? 1 : 0;
    ref.nominal_id = -1;
    ref.pointee_nominal = -1;
    ref.elem_nominal = -1;
    return ref;
}
NollTypeRef noll_type_ref_array(NollType element, size_t length){
    NollTypeRef ref;
    memset(&ref, 0, sizeof(ref));
    ref.kind = NOLL_TYPE_REF_ARRAY;
    ref.scalar = element;
    ref.array_length = length;
    ref.nominal_id = -1;
    ref.pointee_nominal = -1;
    ref.elem_nominal = -1;
    return ref;
}
int noll_type_ref_is_invalid(NollTypeRef type){
    return type.kind == NOLL_TYPE_REF_SCALAR && type.scalar == NOLL_TYPE_INVALID;
}
int noll_type_ref_equal(NollTypeRef a, NollTypeRef b){
    if (a.kind != b.kind)
        return 0;
    switch (a.kind){
    case NOLL_TYPE_REF_SCALAR:
    case NOLL_TYPE_REF_NULL:
        return a.scalar == b.scalar;
    case NOLL_TYPE_REF_POINTER:
        return a.scalar == b.scalar && a.pointee_const == b.pointee_const &&
               a.pointee_nominal == b.pointee_nominal;
    case NOLL_TYPE_REF_ARRAY:
        return a.scalar == b.scalar && a.array_length == b.array_length &&
               a.elem_nominal == b.elem_nominal;
    case NOLL_TYPE_REF_NOMINAL:
    case NOLL_TYPE_REF_FUNC:
        return a.nominal_id == b.nominal_id;
    }
    return 0;
}
int noll_type_ref_is_pointer(NollTypeRef type){
    return type.kind == NOLL_TYPE_REF_POINTER;
}
int noll_type_ref_is_array(NollTypeRef type){
    return type.kind == NOLL_TYPE_REF_ARRAY;
}
void noll_type_ref_format(NollTypeRef type, char *buffer, size_t capacity){
    if (!buffer || !capacity)
        return;
    switch (type.kind){
    case NOLL_TYPE_REF_SCALAR:
        snprintf(buffer, capacity, "%s", noll_type_name(type.scalar));
        return;
    case NOLL_TYPE_REF_POINTER: {
        const char *pointee_name = noll_type_name(type.scalar);
        char nominal_name[128];
        if (type.pointee_nominal >= 0){
            const NollNominal *entry = noll_types_nominal(type.pointee_nominal);
            snprintf(nominal_name, sizeof(nominal_name), "%s", entry ? entry->name : "?");
            pointee_name = nominal_name;
        }
        snprintf(buffer, capacity, "*%s%s", type.pointee_const ? "const " : "", pointee_name);
        return;
    }
    case NOLL_TYPE_REF_ARRAY: {
        const char *elem_name = noll_type_name(type.scalar);
        char nominal_name[128];
        if (type.elem_nominal >= 0){
            const NollNominal *entry = noll_types_nominal(type.elem_nominal);
            snprintf(nominal_name, sizeof(nominal_name), "%s", entry ? entry->name : "?");
            elem_name = nominal_name;
        }
        snprintf(buffer, capacity, "[%s; %zu]", elem_name, type.array_length);
        return;
    }
    case NOLL_TYPE_REF_NOMINAL: {
        const NollNominal *entry = noll_types_nominal(type.nominal_id);
        snprintf(buffer, capacity, "%s", entry ? entry->name : "?");
        return;
    }
    case NOLL_TYPE_REF_NULL:
        snprintf(buffer, capacity, "null");
        return;
    case NOLL_TYPE_REF_FUNC: {
        const NollFuncSig *sig = noll_types_func_signature(type.nominal_id);
        if (!sig){
            snprintf(buffer, capacity, "fn(?)");
            return;
        }
        char params[256];
        size_t used = 0;
        params[0] = '\0';
        for (size_t i = 0; i < sig->parameter_count; i++){
            char piece[96];
            noll_type_ref_format(sig->parameters[i], piece, sizeof(piece));
            int written = snprintf(params + used, sizeof(params) - used, "%s%s", i ? ", " : "", piece);
            if (written < 0 || (size_t)written >= sizeof(params) - used)
                break;
            used += (size_t)written;
        }
        char return_name[96];
        noll_type_ref_format(sig->return_type, return_name, sizeof(return_name));
        snprintf(buffer, capacity, "%sfn(%s) -> %s", sig->is_extern ? "extern \"C\" " : "", params, return_name);
        return;
    }
    }
}
static NollFuncSig *func_sigs = NULL;
static size_t func_sig_count = 0;
static size_t func_sig_capacity = 0;
static NollNominal *nominal_registry = NULL;
static size_t nominal_count = 0;
static size_t nominal_capacity = 0;
static char *dup_name_range(const char *name, size_t length){
    char *copy = malloc(length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, name, length);
    copy[length] = '\0';
    return copy;
}
void noll_types_reset(void){
    for (size_t i = 0; i < func_sig_count; i++)
        free(func_sigs[i].parameters);
    free(func_sigs);
    func_sigs = NULL;
    func_sig_count = 0;
    func_sig_capacity = 0;
    for (size_t i = 0; i < nominal_count; i++){
        free(nominal_registry[i].name);
        for (size_t f = 0; f < nominal_registry[i].field_count; f++){
            free(nominal_registry[i].fields[f].name);
            free(nominal_registry[i].fields[f].payload_types);
        }
        free(nominal_registry[i].fields);
    }
    free(nominal_registry);
    nominal_registry = NULL;
    nominal_count = 0;
    nominal_capacity = 0;
}
int noll_types_find(const char *name, size_t length){
    if (!name)
        return -1;
    for (size_t i = 0; i < nominal_count; i++){
        if (strlen(nominal_registry[i].name) == length && memcmp(nominal_registry[i].name, name, length) == 0)
            return (int)i;
    }
    return -1;
}
int noll_types_find_or_create(const char *name, size_t length){
    int existing = noll_types_find(name, length);
    if (existing >= 0)
        return existing;
    if (nominal_count == nominal_capacity){
        size_t next = nominal_capacity ? nominal_capacity * 2 : 16;
        NollNominal *items = realloc(nominal_registry, next * sizeof(*items));
        if (!items)
            return -1;
        nominal_registry = items;
        nominal_capacity = next;
    }
    NollNominal *entry = &nominal_registry[nominal_count];
    memset(entry, 0, sizeof(*entry));
    entry->name = dup_name_range(name, length);
    if (!entry->name)
        return -1;
    entry->underlying = NOLL_TYPE_INVALID;
    return (int)nominal_count++;
}
const NollNominal *noll_types_nominal(int id){
    if (id < 0 || (size_t)id >= nominal_count)
        return NULL;
    return &nominal_registry[id];
}
void noll_types_set_visibility(int id, int is_private, int module_id){
    if (id < 0 || (size_t)id >= nominal_count)
        return;
    nominal_registry[id].is_private = is_private ? 1 : 0;
    nominal_registry[id].module_id = module_id;
}
int noll_types_define(int id, int is_union, int is_enum, NollType underlying, NollField *fields, size_t field_count){
    if (id < 0 || (size_t)id >= nominal_count)
        return 0;
    NollNominal *entry = &nominal_registry[id];
    if (entry->defined)
        entry->duplicate = 1;
    entry->defined = 1;
    entry->is_union = is_union ? 1 : 0;
    entry->is_enum = is_enum ? 1 : 0;
    entry->underlying = underlying;
    entry->fields = fields;
    entry->field_count = field_count;
    entry->layout_state = 0;
    entry->size = 0;
    entry->alignment = 1;
    return 1;
}
static size_t align_up(size_t value, size_t alignment){
    if (!alignment)
        return value;
    return (value + alignment - 1) & ~(alignment - 1);
}
int noll_types_enum_tagged(int nominal_id){
    const NollNominal *entry = noll_types_nominal(nominal_id);
    if (!entry || !entry->is_enum)
        return 0;
    for (size_t i = 0; i < entry->field_count; i++){
        if (entry->fields[i].payload_count)
            return 1;
    }
    return 0;
}
int noll_types_enum_payload_offset(int nominal_id, size_t variant_index, size_t payload_index, size_t *out_offset){
    const NollNominal *entry = noll_types_nominal(nominal_id);
    if (!entry || !entry->is_enum || variant_index >= entry->field_count || !out_offset)
        return 0;
    const NollField *variant = &entry->fields[variant_index];
    if (payload_index >= variant->payload_count)
        return 0;
    size_t offset = 8;
    for (size_t pi = 0; pi <= payload_index; pi++){
        size_t psize = 0;
        size_t palign = 1;
        if (!noll_type_ref_size_align(variant->payload_types[pi], &psize, &palign))
            return 0;
        offset = align_up(offset, palign);
        if (pi == payload_index){
            *out_offset = offset;
            return 1;
        }
        offset += psize;
    }
    return 0;
}
int noll_types_layout(int id){
    if (id < 0 || (size_t)id >= nominal_count)
        return 0;
    NollNominal *entry = &nominal_registry[id];
    if (!entry->defined)
        return 0;
    if (entry->layout_state == 2)
        return 1;
    if (entry->layout_state == 1 || entry->layout_state == 3)
        return 0;
    entry->layout_state = 1;
    if (entry->is_enum){
        int tagged = 0;
        for (size_t i = 0; i < entry->field_count; i++){
            if (entry->fields[i].payload_count)
                tagged = 1;
        }
        if (!tagged){
            entry->size = noll_type_size(entry->underlying);
            entry->alignment = noll_type_alignment(entry->underlying);
            if (!entry->size){
                entry->layout_state = 3;
                return 0;
            }
            entry->layout_state = 2;
            return 1;
        }
        size_t alignment = 8;
        size_t end_max = 8;
        for (size_t vi = 0; vi < entry->field_count; vi++){
            size_t offset = 8;
            for (size_t pi = 0; pi < entry->fields[vi].payload_count; pi++){
                size_t psize = 0;
                size_t palign = 1;
                if (!noll_type_ref_size_align(entry->fields[vi].payload_types[pi], &psize, &palign)){
                    entry->layout_state = 3;
                    return 0;
                }
                if (palign > alignment)
                    alignment = palign;
                offset = align_up(offset, palign) + psize;
            }
            if (offset > end_max)
                end_max = offset;
        }
        entry->alignment = alignment;
        entry->size = align_up(end_max, alignment);
        entry->layout_state = 2;
        return 1;
    }
    size_t offset = 0;
    size_t alignment = 1;
    size_t max_size = 0;
    for (size_t i = 0; i < entry->field_count; i++){
        size_t field_size = 0;
        size_t field_align = 1;
        if (!noll_type_ref_size_align(entry->fields[i].type, &field_size, &field_align)){
            entry->layout_state = 3;
            return 0;
        }
        if (field_align > alignment)
            alignment = field_align;
        if (entry->is_union){
            entry->fields[i].offset = 0;
            if (field_size > max_size)
                max_size = field_size;
        } else {
            offset = align_up(offset, field_align);
            entry->fields[i].offset = offset;
            offset += field_size;
        }
    }
    entry->alignment = alignment;
    entry->size = align_up(entry->is_union ? max_size : offset, alignment);
    entry->layout_state = 2;
    return 1;
}
int noll_type_ref_size_align(NollTypeRef type, size_t *size, size_t *alignment){
    switch (type.kind){
    case NOLL_TYPE_REF_SCALAR:
        *size = noll_type_size(type.scalar);
        *alignment = noll_type_alignment(type.scalar);
        return *size > 0;
    case NOLL_TYPE_REF_POINTER:
        *size = 8;
        *alignment = 8;
        return 1;
    case NOLL_TYPE_REF_ARRAY: {
        size_t elem_size = 0;
        size_t elem_align = 1;
        NollTypeRef elem = type.elem_nominal >= 0
            ? noll_type_ref_nominal(type.elem_nominal)
            : noll_type_ref_scalar(type.scalar);
        if (!noll_type_ref_size_align(elem, &elem_size, &elem_align))
            return 0;
        if (elem_size && type.array_length > SIZE_MAX / elem_size)
            return 0;
        *size = elem_size * type.array_length;
        *alignment = elem_align;
        return 1;
    }
    case NOLL_TYPE_REF_NULL:
        *size = 8;
        *alignment = 8;
        return 1;
    case NOLL_TYPE_REF_FUNC:
        *size = 8;
        *alignment = 8;
        return 1;
    case NOLL_TYPE_REF_NOMINAL: {
        if (!noll_types_layout(type.nominal_id))
            return 0;
        const NollNominal *entry = noll_types_nominal(type.nominal_id);
        *size = entry->size;
        *alignment = entry->alignment;
        return 1;
    }
    }
    return 0;
}
const NollField *noll_types_field(int nominal_id, const char *name, size_t length){
    const NollNominal *entry = noll_types_nominal(nominal_id);
    if (!entry)
        return NULL;
    for (size_t i = 0; i < entry->field_count; i++){
        if (strlen(entry->fields[i].name) == length && memcmp(entry->fields[i].name, name, length) == 0)
            return &entry->fields[i];
    }
    return NULL;
}
NollTypeRef noll_type_ref_nominal(int nominal_id){
    NollTypeRef ref;
    memset(&ref, 0, sizeof(ref));
    ref.kind = NOLL_TYPE_REF_NOMINAL;
    ref.scalar = NOLL_TYPE_INVALID;
    ref.nominal_id = nominal_id;
    ref.pointee_nominal = -1;
    ref.elem_nominal = -1;
    return ref;
}
NollTypeRef noll_type_ref_pointer_nominal(int nominal_id, int pointee_const){
    NollTypeRef ref;
    memset(&ref, 0, sizeof(ref));
    ref.kind = NOLL_TYPE_REF_POINTER;
    ref.scalar = NOLL_TYPE_INVALID;
    ref.pointee_const = pointee_const ? 1 : 0;
    ref.nominal_id = -1;
    ref.pointee_nominal = nominal_id;
    ref.elem_nominal = -1;
    return ref;
}
NollTypeRef noll_type_ref_array_nominal(int nominal_id, size_t length){
    NollTypeRef ref;
    memset(&ref, 0, sizeof(ref));
    ref.kind = NOLL_TYPE_REF_ARRAY;
    ref.scalar = NOLL_TYPE_INVALID;
    ref.array_length = length;
    ref.nominal_id = -1;
    ref.pointee_nominal = -1;
    ref.elem_nominal = nominal_id;
    return ref;
}
NollTypeRef noll_type_ref_func(int signature_id){
    NollTypeRef ref;
    memset(&ref, 0, sizeof(ref));
    ref.kind = NOLL_TYPE_REF_FUNC;
    ref.nominal_id = signature_id;
    return ref;
}
static int func_sig_equal(const NollFuncSig *a, const NollFuncSig *b){
    if (a->is_extern != b->is_extern || a->parameter_count != b->parameter_count)
        return 0;
    if (!noll_type_ref_equal(a->return_type, b->return_type))
        return 0;
    for (size_t i = 0; i < a->parameter_count; i++){
        if (!noll_type_ref_equal(a->parameters[i], b->parameters[i]))
            return 0;
    }
    return 1;
}
int noll_types_func_register(const NollTypeRef *parameters, size_t count, NollTypeRef return_type, int is_extern){
    NollFuncSig candidate;
    memset(&candidate, 0, sizeof(candidate));
    candidate.parameters = parameters ? (NollTypeRef *)parameters : NULL;
    candidate.parameter_count = count;
    candidate.return_type = return_type;
    candidate.is_extern = is_extern ? 1 : 0;
    /* The caller may pass a stack array; compare before copying. */
    for (size_t i = 0; i < func_sig_count; i++){
        if (func_sig_equal(&func_sigs[i], &candidate))
            return (int)i;
    }
    if (func_sig_count == func_sig_capacity){
        size_t next = func_sig_capacity ? func_sig_capacity * 2 : 16;
        NollFuncSig *items = realloc(func_sigs, next * sizeof(*items));
        if (!items)
            return -1;
        func_sigs = items;
        func_sig_capacity = next;
    }
    NollFuncSig *entry = &func_sigs[func_sig_count];
    memset(entry, 0, sizeof(*entry));
    if (count){
        entry->parameters = malloc(count * sizeof(*entry->parameters));
        if (!entry->parameters)
            return -1;
        memcpy(entry->parameters, parameters, count * sizeof(*entry->parameters));
    }
    entry->parameter_count = count;
    entry->return_type = return_type;
    entry->is_extern = is_extern ? 1 : 0;
    return (int)func_sig_count++;
}
const NollFuncSig *noll_types_func_signature(int signature_id){
    if (signature_id < 0 || (size_t)signature_id >= func_sig_count)
        return NULL;
    return &func_sigs[signature_id];
}

static int class_merge(int a, int b){
    if (a == b)
        return a;
    if (a == NOLL_CLASS_NO_CLASS)
        return b;
    if (b == NOLL_CLASS_NO_CLASS)
        return a;
    if (a == NOLL_CLASS_MEMORY || b == NOLL_CLASS_MEMORY)
        return NOLL_CLASS_MEMORY;
    if (a == NOLL_CLASS_INTEGER || b == NOLL_CLASS_INTEGER)
        return NOLL_CLASS_INTEGER;
    if (a == NOLL_CLASS_SSEUP || b == NOLL_CLASS_SSEUP)
        return NOLL_CLASS_SSEUP;
    return NOLL_CLASS_SSE;
}
static int classify_at_offset(NollTypeRef type, size_t base_offset, int classes[2], size_t size_hint);
static int classify_scalar_at(NollType scalar, size_t offset, size_t size, int classes[2]){
    int cls = noll_type_is_float(scalar) ? NOLL_CLASS_SSE : NOLL_CLASS_INTEGER;
    size_t first = offset / 8;
    size_t last = (offset + size - 1) / 8;
    if (first > 1)
        return 0;
    classes[first] = class_merge(classes[first], cls);
    if (last != first && last <= 1)
        classes[last] = class_merge(classes[last], cls);
    return 1;
}
static int classify_at_offset(NollTypeRef type, size_t base_offset, int classes[2], size_t size_hint){
    (void)size_hint;
    switch (type.kind){
    case NOLL_TYPE_REF_SCALAR:
        return classify_scalar_at(type.scalar, base_offset, noll_type_size(type.scalar), classes);
    case NOLL_TYPE_REF_POINTER:
        return classify_scalar_at(NOLL_TYPE_I64, base_offset, 8, classes);
    case NOLL_TYPE_REF_NULL:
    case NOLL_TYPE_REF_FUNC:
        return classify_scalar_at(NOLL_TYPE_I64, base_offset, 8, classes);
    case NOLL_TYPE_REF_ARRAY: {
        size_t elem_size = 0;
        size_t elem_align = 1;
        NollTypeRef elem = type.elem_nominal >= 0
            ? noll_type_ref_nominal(type.elem_nominal)
            : noll_type_ref_scalar(type.scalar);
        if (!noll_type_ref_size_align(elem, &elem_size, &elem_align) || !elem_size)
            return 0;
        size_t elem_stride = elem_size;
        /* Stride is the element size rounded up to its alignment
         * (types here have size == alignment except arrays). */
        elem_stride = (elem_size + elem_align - 1) & ~(elem_align - 1);
        for (size_t i = 0; i < type.array_length; i++){
            if (!classify_at_offset(elem, base_offset + i * elem_stride, classes, elem_size))
                return 0;
        }
        return 1;
    }
    case NOLL_TYPE_REF_NOMINAL: {
        const NollNominal *entry = noll_types_nominal(type.nominal_id);
        if (!entry || !noll_types_layout(type.nominal_id))
            return 0;
        if (entry->is_enum){
            if (!noll_types_enum_tagged(type.nominal_id))
                return classify_scalar_at(entry->underlying, base_offset, noll_type_size(entry->underlying), classes);
            if (!classify_scalar_at(NOLL_TYPE_I64, base_offset, 8, classes))
                return 0;
            for (size_t vi = 0; vi < entry->field_count; vi++){
                for (size_t pi = 0; pi < entry->fields[vi].payload_count; pi++){
                    size_t poff = 0;
                    if (!noll_types_enum_payload_offset(type.nominal_id, vi, pi, &poff))
                        return 0;
                    if (!classify_at_offset(entry->fields[vi].payload_types[pi], base_offset + poff, classes, 0))
                        return 0;
                }
            }
            return 1;
        }
        for (size_t i = 0; i < entry->field_count; i++){
            if (!classify_at_offset(entry->fields[i].type, base_offset + entry->fields[i].offset, classes, 0))
                return 0;
        }
        return 1;
    }
    }
    return 0;
}
int noll_types_classify(NollTypeRef type, NollAggClass *out){
    size_t size = 0;
    size_t alignment = 0;
    out->memory = 1;
    out->classes[0] = NOLL_CLASS_MEMORY;
    out->classes[1] = NOLL_CLASS_MEMORY;
    if (!noll_type_ref_size_align(type, &size, &alignment))
        return 0;
    /* Scalar and pointer types are not aggregates; callers only
     * classify aggregate refs (nominal/array). */
    if (size > 16)
        return 1;
    int classes[2] = {NOLL_CLASS_NO_CLASS, NOLL_CLASS_NO_CLASS};
    if (!classify_at_offset(type, 0, classes, size))
        return 0;
    /* Post-merger cleanup (System V AMD64 ABI, classification step):
     * any MEMORY eightbyte makes the whole argument MEMORY; an
     * SSEUP eightbyte not preceded by SSE does the same. */
    for (int i = 0; i < 2; i++){
        if (classes[i] == NOLL_CLASS_MEMORY)
            return 1;
    }
    if (classes[1] == NOLL_CLASS_SSEUP && classes[0] != NOLL_CLASS_SSE)
        return 1;
    if (classes[0] == NOLL_CLASS_SSEUP)
        return 1;
    /* An SSEUP second eightbyte after a non-SSE first eightbyte is
     * demoted to SSE (only reachable with vector types, which this
     * language does not have; kept for algorithm completeness). */
    if (classes[1] == NOLL_CLASS_SSEUP && classes[0] != NOLL_CLASS_SSE)
        classes[1] = NOLL_CLASS_SSE;
    out->memory = 0;
    out->classes[0] = classes[0];
    out->classes[1] = classes[1];
    return 1;
}
