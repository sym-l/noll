/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef NOLL_TYPES_H
#define NOLL_TYPES_H
#include <stddef.h>
#include <stdint.h>
/*
 * Built-in types of the statically typed language. The set is fixed
 * by the language design (docs/language-design.md); user-defined
 * aggregate types are layered on top of this enumeration in later
 * increments. NOLL_TYPE_INVALID marks the absence of an annotation,
 * so a zero-initialized AST node means "no annotation written".
 */
typedef enum {
    NOLL_TYPE_INVALID = -1,
    NOLL_TYPE_VOID,
    NOLL_TYPE_BOOL,
    NOLL_TYPE_I8,
    NOLL_TYPE_I16,
    NOLL_TYPE_I32,
    NOLL_TYPE_I64,
    NOLL_TYPE_U8,
    NOLL_TYPE_U16,
    NOLL_TYPE_U32,
    NOLL_TYPE_U64,
    NOLL_TYPE_F32,
    NOLL_TYPE_F64,
    NOLL_TYPE_CHAR
} NollType;
const char *noll_type_name(NollType type);
NollType noll_type_from_name(const char *name, size_t length);
int noll_type_is_integer(NollType type);
int noll_type_is_signed(NollType type);
int noll_type_is_float(NollType type);
size_t noll_type_size(NollType type);
size_t noll_type_alignment(NollType type);
/* Only i64 and f64 (and the legacy unannotated f64) are lowered by
 * the native backend in the current increment; every other built-in
 * type is recognized by the parser and the type checker and then
 * rejected with an explicit diagnostic instead of being silently
 * approximated. */
int noll_type_lowering_supported(NollType type);
const char *noll_type_status_note(NollType type);
/*
 * Referential types. A pointer type names a scalar pointee and
 * whether the pointee may be written through it (`*T` may,
 * `*const T` may not). An array type names a scalar element type
 * and a compile-time length. Pointers to pointers and arrays of
 * pointers are not part of this increment; the checker rejects
 * them with a diagnostic. The null type is the type of the `null`
 * literal and is compatible with every pointer type.
 */
typedef enum {
    NOLL_TYPE_REF_SCALAR,
    NOLL_TYPE_REF_POINTER,
    NOLL_TYPE_REF_ARRAY,
    NOLL_TYPE_REF_NULL,
    NOLL_TYPE_REF_NOMINAL,
    NOLL_TYPE_REF_FUNC
} NollTypeRefKind;
typedef struct {
    NollTypeRefKind kind;
    NollType scalar;
    int pointee_const;
    size_t array_length;
    int nominal_id;
    int pointee_nominal;
    int elem_nominal;
} NollTypeRef;
NollTypeRef noll_type_ref_scalar(NollType type);
NollTypeRef noll_type_ref_pointer(NollType pointee, int pointee_const);
NollTypeRef noll_type_ref_array(NollType element, size_t length);
int noll_type_ref_is_invalid(NollTypeRef type);
int noll_type_ref_equal(NollTypeRef a, NollTypeRef b);
int noll_type_ref_is_pointer(NollTypeRef type);
int noll_type_ref_is_array(NollTypeRef type);
void noll_type_ref_format(NollTypeRef type, char *buffer, size_t capacity);
NollTypeRef noll_type_ref_nominal(int nominal_id);
NollTypeRef noll_type_ref_pointer_nominal(int nominal_id, int pointee_const);
NollTypeRef noll_type_ref_array_nominal(int nominal_id, size_t length);
NollTypeRef noll_type_ref_func(int signature_id);
/*
 * Function signatures for function-pointer types. A function type
 * names its parameter types, its return type, and its calling
 * convention (`extern "C"` or internal noll). Signatures are
 * interned: structurally equal signatures share one id, so type
 * equality for function types is an integer comparison. A
 * function pointer value is one machine word (a code address
 * natively), exactly like a data pointer; the kind distinction
 * exists so the checker can keep the two apart.
 */
typedef struct {
    NollTypeRef *parameters;
    size_t parameter_count;
    NollTypeRef return_type;
    int is_extern;
} NollFuncSig;
int noll_types_func_register(const NollTypeRef *parameters, size_t count, NollTypeRef return_type, int is_extern);
const NollFuncSig *noll_types_func_signature(int signature_id);
/*
 * Nominal type registry: struct, union, and enum declarations for
 * one program, keyed by stable integer ids assigned at parse time
 * (forward references create placeholder entries that the later
 * declaration fills). Layout (field offsets, size, alignment) is
 * computed here, once, and shared by every later pass. The
 * registry is reset by noll_types_reset(), which the parser calls
 * when a new program begins.
 */
typedef struct {
    char *name;
    NollTypeRef type;
    size_t offset;
    int64_t discriminant;
    /* Enum variants only: payload types in declaration order
     * (empty for unit variants and for untagged enums). */
    NollTypeRef *payload_types;
    size_t payload_count;
} NollField;
typedef struct {
    char *name;
    int is_union;
    int is_enum;
    NollType underlying;
    NollField *fields;
    size_t field_count;
    size_t size;
    size_t alignment;
    int defined;
    int duplicate;
    int layout_state;
    int is_private;
    int module_id;
} NollNominal;
void noll_types_reset(void);
int noll_types_find(const char *name, size_t length);
int noll_types_find_or_create(const char *name, size_t length);
const NollNominal *noll_types_nominal(int id);
int noll_types_define(int id, int is_union, int is_enum, NollType underlying,
                     NollField *fields, size_t field_count);
void noll_types_set_visibility(int id, int is_private, int module_id);
int noll_types_layout(int id);
int noll_type_ref_size_align(NollTypeRef type, size_t *size, size_t *alignment);
const NollField *noll_types_field(int nominal_id, const char *name, size_t length);
/*
 * System V AMD64 eightbyte classification (docs/c-interop.md).
 * Classes: 0 NO_CLASS, 1 INTEGER, 2 SSE, 3 SSEUP, 4 MEMORY.
 * classes[i] is the class of eightbyte i (only the first two are
 * meaningful for MEMORY aggregates). Returns 0 when the type has
 * no layout (incomplete or recursive by value).
 */
#define NOLL_CLASS_NO_CLASS 0
#define NOLL_CLASS_INTEGER 1
#define NOLL_CLASS_SSE 2
#define NOLL_CLASS_SSEUP 3
#define NOLL_CLASS_MEMORY 4
typedef struct {
    int memory;
    int classes[2];
} NollAggClass;
int noll_types_classify(NollTypeRef type, NollAggClass *out);
/* Tagged enums (any variant carries payloads) store a word tag
 * (the discriminant) followed by the active variant's payloads
 * packed by the usual alignment rule starting at byte 8. */
int noll_types_enum_tagged(int nominal_id);
int noll_types_enum_payload_offset(int nominal_id, size_t variant_index, size_t payload_index, size_t *out_offset);
#endif
