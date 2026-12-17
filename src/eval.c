/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include "eval.h"
#include <stdio.h>
#include <stdint.h>

#define MAX_EVAL_DEPTH 256
#define MAX_STMT_DEPTH 256
#define MAX_LOOP_ITERATIONS 100000ul
static unsigned long loop_iterations;
/* Enclosing function return nominal id while its body runs
 * (for `?` error propagation); saved/restored per call. */
static int eval_try_return_nominal = -1;

typedef double (*MathFunction)(double);
static double builtin_identity(double value){
    return value;
}
static double trunc_to_width(double value, int width, int is_unsigned){
    int64_t truncated = (int64_t)value;
    uint64_t bits = (uint64_t)truncated & ((width >= 64) ? ~0ULL : ((1ULL << width) - 1ULL));
    if (is_unsigned)
        return (double)bits;
    if (width < 64 && (bits & (1ULL << (width - 1))))
        bits |= ~((width >= 64) ? ~0ULL : ((1ULL << width) - 1ULL));
    return (double)(int64_t)bits;
}
static double builtin_to_i8(double v){ return trunc_to_width(v, 8, 0); }
static double builtin_to_i16(double v){ return trunc_to_width(v, 16, 0); }
static double builtin_to_u8(double v){ return trunc_to_width(v, 8, 1); }
static double builtin_to_u16(double v){ return trunc_to_width(v, 16, 1); }
static double builtin_to_u32(double v){ return trunc_to_width(v, 32, 1); }
static double builtin_to_u64(double v){ return (double)(uint64_t)(int64_t)v; }
static double builtin_trunc32(double value){
    uint32_t bits = (uint32_t)(int64_t)value;
    return bits <= 2147483647u ? (double)bits : (double)((int64_t)bits - 4294967296LL);
}
static double builtin_print(double value){
    printf("%.17g\n", value);
    fflush(stdout);
    return value;
}
static int read_input_double(double *result){
    char buffer[256];
    if (!fgets(buffer, sizeof(buffer), stdin))
        return 0;
    char *end = NULL;
    double value = strtod(buffer, &end);
    if (end == buffer)
        return 0;
    *result = value;
    return 1;
}

typedef struct {
    const char *name;
    MathFunction function;
} BuiltinFunction;

static const BuiltinFunction builtins[] = {
    {"sin", sin},
    {"cos", cos},
    {"tan", tan},
    {"asin", asin},
    {"acos", acos},
    {"atan", atan},
    {"sqrt", sqrt},
    {"abs", fabs},
    {"log", log},
    {"log10", log10},
    {"log2", log2},
    {"exp", exp},
    {"floor", floor},
    {"ceil", ceil},
    {"round", round},
    {"print", builtin_print},
    {"to_i64", trunc},
    {"to_f64", builtin_identity},
    {"to_i32", builtin_trunc32},
    {"to_i8", builtin_to_i8},
    {"to_i16", builtin_to_i16},
    {"to_u8", builtin_to_u8},
    {"to_u16", builtin_to_u16},
    {"to_u32", builtin_to_u32},
    {"to_u64", builtin_to_u64},
    {"to_char", builtin_to_i8}
};

int eval_is_builtin_function(const char *name){
    if (!name || !name[0])
        return 0;
    if (strcmp(name, "pow") == 0 || strcmp(name, "input") == 0 ||
        strcmp(name, "alloc") == 0 || strcmp(name, "free") == 0 ||
        strcmp(name, "ptr_add") == 0 || strcmp(name, "panic") == 0)
        return 1;
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); i++){
        if (strcmp(name, builtins[i].name) == 0)
            return 1;
    }
    return 0;
}
static EvalStatus eval_node(const Expr *expr, const Environment *env, double *result, unsigned depth);
static EvalStatus eval_statement_node(const Stmt *stmt, Environment *env, double *result, unsigned depth);

static int ref_is_scalar(NollTypeRef ref, NollType type){
    return ref.kind == NOLL_TYPE_REF_SCALAR && ref.scalar == type;
}
static int scalar_kind_of(NollType type){
    if (type == NOLL_TYPE_CHAR || type == NOLL_TYPE_I8)
        return 3;
    if (type == NOLL_TYPE_U8)
        return 4;
    if (type == NOLL_TYPE_I64 || type == NOLL_TYPE_I32)
        return 1;
    if (type == NOLL_TYPE_BOOL)
        return 2;
    return 0;
}
static int expr_is_int_literal_like(const Expr *expr){
    if (!expr)
        return 0;
    switch (expr->kind){
    case EXPR_NUMBER:
        return expr->as.number.lexeme && !strchr(expr->as.number.lexeme, '.') &&
               !strchr(expr->as.number.lexeme, 'e') && !strchr(expr->as.number.lexeme, 'E');
    case EXPR_UNARY:
        return expr->as.unary.op == UNARY_NEGATIVE && expr_is_int_literal_like(expr->as.unary.operand);
    case EXPR_BINARY:
        if (expr->as.binary.op == BINARY_ADD || expr->as.binary.op == BINARY_SUB ||
            expr->as.binary.op == BINARY_MUL || expr->as.binary.op == BINARY_DIV ||
            expr->as.binary.op == BINARY_MOD)
            return expr_is_int_literal_like(expr->as.binary.left) && expr_is_int_literal_like(expr->as.binary.right);
        return 0;
    default:
        return 0;
    }
}
static int expr_is_typed_int(const Expr *expr, const Environment *env){
    if (!expr)
        return 0;
    switch (expr->kind){
    case EXPR_SYMBOL:
        return environment_is_int_var(env, expr->as.symbol.name) == 1;
    case EXPR_UNARY:
        return expr->as.unary.op == UNARY_NEGATIVE && expr_is_typed_int(expr->as.unary.operand, env);
    case EXPR_BINARY:
        if (expr->as.binary.op == BINARY_ADD || expr->as.binary.op == BINARY_SUB ||
            expr->as.binary.op == BINARY_MUL || expr->as.binary.op == BINARY_DIV ||
            expr->as.binary.op == BINARY_MOD)
            return expr_is_typed_int(expr->as.binary.left, env) && expr_is_typed_int(expr->as.binary.right, env);
        return 0;
    case EXPR_CALL: {
        if (strcmp(expr->as.call.name, "to_i64") == 0)
            return 1;
        const FunctionEntry *function = environment_get_function(env, expr->as.call.name);
        return function && ref_is_scalar(function->return_type, NOLL_TYPE_I64);
    }
    default:
        return 0;
    }
}
static int int_mode_for_binary(const Expr *expr, const Environment *env){
    int left_typed = expr_is_typed_int(expr->as.binary.left, env);
    int right_typed = expr_is_typed_int(expr->as.binary.right, env);
    if (!left_typed && !right_typed)
        return 0;
    int left_ok = left_typed || expr_is_int_literal_like(expr->as.binary.left);
    int right_ok = right_typed || expr_is_int_literal_like(expr->as.binary.right);
    return left_ok && right_ok;
}
/* Exact int64 evaluation for integer-literal-like expressions and
 * int variables. The evaluator's double representation cannot
 * distinguish INT64_MAX from 2^63, so converting operand doubles
 * back to int64_t is UB/wrong at the extremes; exact evaluation
 * keeps bits in int64_t (wrapping arithmetic, matching the
 * language overflow rule). Returns EVAL_INVALID_EXPRESSION when
 * the expression is not exactly evaluable (caller falls back to
 * the double conversion). */
static EvalStatus eval_int_exact(const Expr *expr, const Environment *env, int64_t *out){
    if (!expr || !out)
        return EVAL_INVALID_EXPRESSION;
    switch (expr->kind){
    case EXPR_NUMBER:
        if (!noll_int_literal_is_integer(expr->as.number.lexeme))
            return EVAL_INVALID_EXPRESSION;
        *out = noll_parse_int_literal_bits(expr->as.number.lexeme);
        return EVAL_OK;
    case EXPR_SYMBOL:
        return environment_get_int_value(env, expr->as.symbol.name, out) ? EVAL_OK : EVAL_INVALID_EXPRESSION;
    case EXPR_UNARY: {
        if (expr->as.unary.op != UNARY_NEGATIVE && expr->as.unary.op != UNARY_POSITIVE)
            return EVAL_INVALID_EXPRESSION;
        int64_t operand = 0;
        EvalStatus status = eval_int_exact(expr->as.unary.operand, env, &operand);
        if (status != EVAL_OK)
            return status;
        *out = expr->as.unary.op == UNARY_NEGATIVE ? (int64_t)(0ULL - (uint64_t)operand) : operand;
        return EVAL_OK;
    }
    case EXPR_BINARY: {
        if (expr->as.binary.op != BINARY_ADD && expr->as.binary.op != BINARY_SUB &&
            expr->as.binary.op != BINARY_MUL && expr->as.binary.op != BINARY_DIV &&
            expr->as.binary.op != BINARY_MOD)
            return EVAL_INVALID_EXPRESSION;
        int64_t left = 0;
        int64_t right = 0;
        EvalStatus status = eval_int_exact(expr->as.binary.left, env, &left);
        if (status != EVAL_OK)
            return status;
        status = eval_int_exact(expr->as.binary.right, env, &right);
        if (status != EVAL_OK)
            return status;
        switch (expr->as.binary.op){
        case BINARY_ADD: *out = (int64_t)((uint64_t)left + (uint64_t)right); break;
        case BINARY_SUB: *out = (int64_t)((uint64_t)left - (uint64_t)right); break;
        case BINARY_MUL: *out = (int64_t)((uint64_t)left * (uint64_t)right); break;
        case BINARY_DIV:
            if (right == 0)
                return EVAL_DIVISION_BY_ZERO;
            if (left == INT64_MIN && right == -1)
                return EVAL_MATH_ERROR;
            *out = left / right;
            break;
        case BINARY_MOD:
            if (right == 0)
                return EVAL_DIVISION_BY_ZERO;
            if (left == INT64_MIN && right == -1)
                return EVAL_MATH_ERROR;
            *out = left % right;
            break;
        default:
            return EVAL_INVALID_EXPRESSION;
        }
        return EVAL_OK;
    }
    default:
        return EVAL_INVALID_EXPRESSION;
    }
}
static EvalStatus int_operand_value(const Expr *expr, const Environment *env, double double_value, int64_t *out){
    EvalStatus status = eval_int_exact(expr, env, out);
    if (status == EVAL_OK)
        return EVAL_OK;
    if (status != EVAL_INVALID_EXPRESSION)
        return status;
    *out = (int64_t)double_value;
    return EVAL_OK;
}
static int ref_category_kind(NollTypeRef ref);
static int expr_nominal_type(const Expr *expr, const Environment *env, int *nominal_out);
static EvalStatus eval_object_address(const Expr *expr, Environment *env, size_t *address_out, unsigned depth);
static int expr_pointee_kind(const Expr *expr, const Environment *env, int *kind_out){
    if (!expr)
        return 0;
    switch (expr->kind){
    case EXPR_SYMBOL: {
        int kind = 0;
        int ptr_kind = 0;
        size_t length = 0;
        size_t address = 0;
        int elem_kind = 0;
        if (environment_entry_info(env, expr->as.symbol.name, &kind, &ptr_kind, &length, &address, &elem_kind) < 0)
            return 0;
        if (kind == 3){
            *kind_out = ptr_kind;
            return 1;
        }
        return 0;
    }
    case EXPR_CALL: {
        const FunctionEntry *function = environment_get_function(env, expr->as.call.name);
        if (function && function->return_type.kind == NOLL_TYPE_REF_POINTER){
            *kind_out = scalar_kind_of(function->return_type.scalar);
            return 1;
        }
        return 0;
    }
    case EXPR_UNARY:
        if (expr->as.unary.op == UNARY_ADDR){
            const Expr *operand = expr->as.unary.operand;
            if (operand->kind == EXPR_SYMBOL){
                int kind = 0;
                int ptr_kind = 0;
                size_t length = 0;
                size_t address = 0;
                int elem_kind = 0;
                if (environment_entry_info(env, operand->as.symbol.name, &kind, &ptr_kind, &length, &address, &elem_kind) < 0)
                    return 0;
                if (length)
                    *kind_out = elem_kind;
                else if (kind == 3)
                    *kind_out = ptr_kind;
                else
                    *kind_out = kind;
                return 1;
            }
            if (operand->kind == EXPR_INDEX)
                return expr_pointee_kind(operand, env, kind_out);
            return 0;
        }
        return 0;
    case EXPR_INDEX:
        return expr_pointee_kind(expr->as.index.base, env, kind_out);
    default:
        return 0;
    }
}
static int expr_element_kind(const Expr *expr, const Environment *env, int *kind_out){
    if (!expr)
        return 0;
    if (expr->kind == EXPR_FIELD){
        int nominal_id = -1;
        if (!expr_nominal_type(expr->as.field.base, env, &nominal_id))
            return 0;
        const NollField *field = noll_types_field(nominal_id, expr->as.field.field, strlen(expr->as.field.field));
        if (!field)
            return 0;
        if (field->type.kind == NOLL_TYPE_REF_ARRAY){
            *kind_out = ref_category_kind(field->type.elem_nominal >= 0
                ? noll_type_ref_nominal(field->type.elem_nominal)
                : noll_type_ref_scalar(field->type.scalar));
            return 1;
        }
        if (field->type.kind == NOLL_TYPE_REF_POINTER){
            *kind_out = ref_category_kind(field->type.pointee_nominal >= 0
                ? noll_type_ref_nominal(field->type.pointee_nominal)
                : noll_type_ref_scalar(field->type.scalar));
            return 1;
        }
        return 0;
    }
    if (expr->kind == EXPR_SYMBOL){
        int kind = 0;
        int ptr_kind = 0;
        size_t length = 0;
        size_t address = 0;
        int elem_kind = 0;
        if (environment_entry_info(env, expr->as.symbol.name, &kind, &ptr_kind, &length, &address, &elem_kind) < 0)
            return 0;
        if (length){
            *kind_out = elem_kind;
            return 1;
        }
        if (kind == 3){
            *kind_out = ptr_kind;
            return 1;
        }
        return 0;
    }
    return expr_pointee_kind(expr, env, kind_out);
}
static EvalStatus read_memory_value(Environment *env, size_t address, int kind, double *result){
    if (!address)
        return EVAL_INVALID_EXPRESSION;
    if (kind == 0){
        double value = 0.0;
        if (!environment_mem_read(env, address, &value, sizeof(value)))
            return EVAL_INVALID_EXPRESSION;
        *result = value;
        return EVAL_OK;
    }
    if (kind == 3 || kind == 4){
        unsigned char byte = 0;
        if (!environment_mem_read(env, address, &byte, sizeof(byte)))
            return EVAL_INVALID_EXPRESSION;
        *result = kind == 3 ? (double)(int8_t)byte : (double)byte;
        return EVAL_OK;
    }
    int64_t value = 0;
    if (!environment_mem_read(env, address, &value, sizeof(value)))
        return EVAL_INVALID_EXPRESSION;
    *result = kind == 2 ? (value ? 1.0 : 0.0) : (double)value;
    return EVAL_OK;
}
static EvalStatus write_memory_value(Environment *env, size_t address, int kind, double value){
    if (!address)
        return EVAL_INVALID_EXPRESSION;
    if (kind == 0)
        return environment_mem_write(env, address, &value, sizeof(value)) ? EVAL_OK : EVAL_INVALID_EXPRESSION;
    if (kind == 3 || kind == 4){
        unsigned char byte = (unsigned char)(int64_t)value;
        return environment_mem_write(env, address, &byte, sizeof(byte)) ? EVAL_OK : EVAL_INVALID_EXPRESSION;
    }
    int64_t stored = kind == 2 ? (value != 0.0) : (int64_t)value;
    return environment_mem_write(env, address, &stored, sizeof(stored)) ? EVAL_OK : EVAL_INVALID_EXPRESSION;
}
static EvalStatus eval_node(const Expr *expr, const Environment *env, double *result, unsigned depth);
static EvalStatus eval_index_address(const Expr *expr, Environment *env, size_t *address_out, int *kind_out, unsigned depth){
    /* expr is EXPR_INDEX. */
    int kind = 0;
    if (!expr_element_kind(expr->as.index.base, env, &kind))
        return EVAL_INVALID_EXPRESSION;
    double index_value = 0.0;
    EvalStatus status = eval_node(expr->as.index.index, env, &index_value, depth + 1);
    if (status != EVAL_OK)
        return status;
    int64_t index = (int64_t)index_value;
    size_t base_address = 0;
    int base_is_array = 0;
    if (expr->as.index.base->kind == EXPR_SYMBOL){
        int entry_kind = 0;
        int ptr_kind = 0;
        size_t length = 0;
        size_t address = 0;
        int elem_kind = 0;
        if (environment_entry_info(env, expr->as.index.base->as.symbol.name, &entry_kind, &ptr_kind, &length, &address, &elem_kind) < 0)
            return EVAL_UNDEFINED_SYMBOL;
        if (length){
            base_is_array = 1;
            base_address = address;
        }
    }
    if (!base_is_array && expr->as.index.base->kind == EXPR_FIELD){
        int field_nominal = -1;
        int field_is_pointer = 0;
        if (expr_nominal_type(expr->as.index.base->as.field.base, env, &field_nominal)){
            const NollField *fld = noll_types_field(field_nominal, expr->as.index.base->as.field.field,
                strlen(expr->as.index.base->as.field.field));
            field_is_pointer = fld && fld->type.kind == NOLL_TYPE_REF_POINTER;
        }
        if (!field_is_pointer){
            status = eval_object_address(expr->as.index.base, env, &base_address, depth + 1);
            if (status != EVAL_OK)
                return status;
            base_is_array = 1;
        }
    }
    if (!base_is_array) {
        double pointer_value = 0.0;
        status = eval_node(expr->as.index.base, env, &pointer_value, depth + 1);
        if (status != EVAL_OK)
            return status;
        base_address = (size_t)(int64_t)pointer_value;
    }
    if (!base_address)
        return EVAL_INVALID_EXPRESSION;
    /* Signed offset computation with a bounds sanity check against
     * the shared registry is done by the memory read/write helpers. */
    {
        int64_t stride = (!base_is_array && (kind == 3 || kind == 4)) ? 1 : 8;
        *address_out = (size_t)((int64_t)base_address + index * stride);
    }
    *kind_out = kind;
    return EVAL_OK;
}
static EvalStatus eval_index_address(const Expr *expr, Environment *env, size_t *address_out, int *kind_out, unsigned depth);
static int ref_category_kind(NollTypeRef ref){
    if (ref.kind == NOLL_TYPE_REF_SCALAR)
        return scalar_kind_of(ref.scalar);
    if (ref.kind == NOLL_TYPE_REF_NOMINAL){
        const NollNominal *entry = noll_types_nominal(ref.nominal_id);
        if (entry && entry->is_enum)
            return scalar_kind_of(entry->underlying);
        return 1;
    }
    return 1;
}
static int expr_nominal_type(const Expr *expr, const Environment *env, int *nominal_out){
    if (!expr)
        return 0;
    switch (expr->kind){
    case EXPR_SYMBOL: {
        int nominal = environment_entry_nominal(env, expr->as.symbol.name);
        /* Struct variables carry their own nominal id; pointer
         * variables carry the pointee nominal id in the same field
         * when set through a nominal pointer annotation. The caller
         * distinguishes by also checking entry kind where needed. */
        if (nominal < 0)
            return 0;
        *nominal_out = nominal;
        return 1;
    }
    case EXPR_FIELD: {
        int base_nominal = -1;
        if (!expr_nominal_type(expr->as.field.base, env, &base_nominal))
            return 0;
        /* If base was a pointer, nominal is the pointee; if a struct
         * value, nominal is its type. Either way the field lookup is
         * on that nominal. */
        const NollField *field = noll_types_field(base_nominal, expr->as.field.field, strlen(expr->as.field.field));
        if (!field)
            return 0;
        if (field->type.kind == NOLL_TYPE_REF_NOMINAL){
            *nominal_out = field->type.nominal_id;
            return 1;
        }
        if (field->type.kind == NOLL_TYPE_REF_POINTER && field->type.pointee_nominal >= 0){
            *nominal_out = field->type.pointee_nominal;
            return 1;
        }
        return 0;
    }
    case EXPR_INDEX: {
        int base_nominal = -1;
        if (expr->as.index.base->kind == EXPR_SYMBOL){
            int nominal = environment_entry_nominal(env, expr->as.index.base->as.symbol.name);
            const NollNominal *entry = nominal >= 0 ? noll_types_nominal(nominal) : NULL;
            if (entry && !entry->is_enum)
                return 0;
            /* Array of nominal elements: entry nominal is the array
             * variable's own id only for objects; array variables
             * store -1 here, so fall through to element predicate. */
            (void)base_nominal;
            return 0;
        }
        return 0;
    }
    case EXPR_STRUCT_INIT:
        *nominal_out = expr->as.struct_init.nominal_id;
        return 1;
    case EXPR_UNARY:
        if (expr->as.unary.op == UNARY_DEREF){
            return expr_nominal_type(expr->as.unary.operand, env, nominal_out);
        }
        return 0;
    default:
        return 0;
    }
}
static EvalStatus eval_object_address(const Expr *expr, Environment *env, size_t *address_out, unsigned depth);
static EvalStatus eval_struct_init_into(Environment *env, size_t address, int nominal_id, const Expr *init, unsigned depth){
    const NollNominal *entry = noll_types_nominal(nominal_id);
    if (!entry || (entry->is_enum && !noll_types_enum_tagged(nominal_id)))
        return EVAL_INVALID_EXPRESSION;
    if (init->kind == EXPR_SYMBOL){
        int kind = 0;
        int ptr_kind = 0;
        size_t length = 0;
        size_t source_address = 0;
        int elem_kind = 0;
        if (environment_entry_info(env, init->as.symbol.name, &kind, &ptr_kind, &length, &source_address, &elem_kind) < 0 || !source_address)
            return EVAL_INVALID_EXPRESSION;
        if (!environment_mem_read(env, source_address, env->memory->bytes + address, 0))
            return EVAL_INVALID_EXPRESSION;
        /* Byte copy through the shared registry buffer. */
        if (address + entry->size > env->memory->used || source_address + entry->size > env->memory->used)
            return EVAL_INVALID_EXPRESSION;
        memcpy(env->memory->bytes + address, env->memory->bytes + source_address, entry->size);
        return EVAL_OK;
    }
    if (!noll_types_layout(nominal_id))
        return EVAL_INVALID_EXPRESSION;
    entry = noll_types_nominal(nominal_id);
    if (init->kind != EXPR_STRUCT_INIT){
        double address_value = 0.0;
        EvalStatus status = eval_node(init, env, &address_value, depth + 1);
        if (status != EVAL_OK)
            return status;
        size_t source_address = (size_t)(int64_t)address_value;
        if (!source_address || source_address + entry->size > env->memory->used || address + entry->size > env->memory->used)
            return EVAL_INVALID_EXPRESSION;
        memcpy(env->memory->bytes + address, env->memory->bytes + source_address, entry->size);
        return EVAL_OK;
    }
    for (size_t i = 0; i < init->as.struct_init.field_count; i++){
        const char *fname = init->as.struct_init.field_names[i];
        const NollField *field = noll_types_field(nominal_id, fname, strlen(fname));
        if (!field)
            return EVAL_INVALID_EXPRESSION;
        size_t field_address = address + field->offset;
        const Expr *value_expr = init->as.struct_init.values[i];
        if (field->type.kind == NOLL_TYPE_REF_ARRAY && value_expr->kind == EXPR_ARRAY_INIT){
            int elem_kind = ref_category_kind(field->type.elem_nominal >= 0
                ? noll_type_ref_nominal(field->type.elem_nominal)
                : noll_type_ref_scalar(field->type.scalar));
            for (size_t e = 0; e < value_expr->as.array_init.element_count; e++){
                double element = 0.0;
                EvalStatus status = eval_node(value_expr->as.array_init.elements[e], env, &element, depth + 1);
                if (status != EVAL_OK)
                    return status;
                status = write_memory_value(env, field_address + e * 8, elem_kind, element);
                if (status != EVAL_OK)
                    return status;
            }
            continue;
        }
        if (field->type.kind == NOLL_TYPE_REF_NOMINAL && (!noll_types_nominal(field->type.nominal_id)->is_enum || noll_types_enum_tagged(field->type.nominal_id))){
            EvalStatus status = eval_struct_init_into(env, field_address, field->type.nominal_id, value_expr, depth + 1);
            if (status != EVAL_OK)
                return status;
            continue;
        }
        double value = 0.0;
        EvalStatus status = eval_node(value_expr, env, &value, depth + 1);
        if (status != EVAL_OK)
            return status;
        status = write_memory_value(env, field_address, ref_category_kind(field->type), value);
        if (status != EVAL_OK)
            return status;
    }
    return EVAL_OK;
}
static EvalStatus eval_object_address(const Expr *expr, Environment *env, size_t *address_out, unsigned depth){
    if (!expr)
        return EVAL_INVALID_EXPRESSION;
    switch (expr->kind){
    case EXPR_SYMBOL: {
        int kind = 0;
        int ptr_kind = 0;
        size_t length = 0;
        size_t address = 0;
        int elem_kind = 0;
        if (environment_entry_info(env, expr->as.symbol.name, &kind, &ptr_kind, &length, &address, &elem_kind) < 0 || !address)
            return EVAL_UNDEFINED_SYMBOL;
        *address_out = address;
        return EVAL_OK;
    }
    case EXPR_FIELD: {
        int nominal_id = -1;
        /* Base may be a struct value (address is its storage) or a
         * pointer to a struct (address is the pointer value). */
        size_t base_address = 0;
        int base_kind = 0;
        int ptr_kind = 0;
        size_t length = 0;
        size_t entry_address = 0;
        int elem_kind = 0;
        const Expr *base = expr->as.field.base;
        if (base->kind == EXPR_SYMBOL &&
            environment_entry_info(env, base->as.symbol.name, &base_kind, &ptr_kind, &length, &entry_address, &elem_kind) >= 0 &&
            base_kind == 3){
            double pointer_value = 0.0;
            EvalStatus status = eval_node(base, env, &pointer_value, depth + 1);
            if (status != EVAL_OK)
                return status;
            base_address = (size_t)(int64_t)pointer_value;
            nominal_id = environment_entry_nominal(env, base->as.symbol.name);
        } else {
            EvalStatus status = eval_object_address(base, env, &base_address, depth + 1);
            if (status != EVAL_OK)
                return status;
            if (!expr_nominal_type(base, env, &nominal_id))
                return EVAL_INVALID_EXPRESSION;
            /* A pointer-valued field in the middle of the chain is
             * dereferenced: the next field lives at the address the
             * field contains, not at the field's own storage. */
            if (base->kind == EXPR_FIELD){
                int parent_nominal = -1;
                if (expr_nominal_type(base->as.field.base, env, &parent_nominal)){
                    const NollField *parent_field = noll_types_field(parent_nominal, base->as.field.field, strlen(base->as.field.field));
                    if (parent_field && parent_field->type.kind == NOLL_TYPE_REF_POINTER){
                        int64_t pointer_value = 0;
                        if (!environment_mem_read(env, base_address, &pointer_value, sizeof(pointer_value)))
                            return EVAL_INVALID_EXPRESSION;
                        base_address = (size_t)pointer_value;
                        nominal_id = parent_field->type.pointee_nominal;
                    }
                }
            }
        }
        if (nominal_id < 0){
            /* Pointer base whose nominal came from the entry field. */
            nominal_id = environment_entry_nominal(env, base->kind == EXPR_SYMBOL ? base->as.symbol.name : "");
            if (nominal_id < 0 && !expr_nominal_type(base, env, &nominal_id))
                return EVAL_INVALID_EXPRESSION;
        }
        const NollField *field = noll_types_field(nominal_id, expr->as.field.field, strlen(expr->as.field.field));
        if (!field)
            return EVAL_INVALID_EXPRESSION;
        *address_out = base_address + field->offset;
        return EVAL_OK;
    }
    case EXPR_INDEX: {
        size_t address = 0;
        int kind = 0;
        EvalStatus status = eval_index_address(expr, env, &address, &kind, depth);
        if (status != EVAL_OK)
            return status;
        *address_out = address;
        return EVAL_OK;
    }
    case EXPR_UNARY:
        if (expr->as.unary.op == UNARY_DEREF){
            double pointer_value = 0.0;
            EvalStatus status = eval_node(expr->as.unary.operand, env, &pointer_value, depth + 1);
            if (status != EVAL_OK)
                return status;
            *address_out = (size_t)(int64_t)pointer_value;
            return EVAL_OK;
        }
        return EVAL_INVALID_EXPRESSION;
    default:
        return EVAL_INVALID_EXPRESSION;
    }
}
static EvalStatus eval_call(const Expr *expr, const Environment *env, double *result, unsigned depth){
    const char *name = expr->as.call.name;
    size_t count = expr->as.call.argument_count;
    const FunctionEntry *indirect_function = NULL;
    if (environment_entry_info(env, name, &(int){0}, &(int){0}, &(size_t){0}, &(size_t){0}, &(int){0}) >= 0){
        /* A variable with this name may shadow a function (legacy
         * sub: `let f = 10; fn f() ...; f()` calls the function).
         * Only treat the variable as a function pointer when its
         * value decodes to a registered function that is not the
         * directly named one under a different identity. */
        double fp_value = 0.0;
        if (environment_get(env, name, &fp_value) && fp_value > 0.0){
            const FunctionEntry *decoded = environment_get_function_by_serial(env, (int)fp_value - 1);
            const FunctionEntry *direct = environment_get_function(env, name);
            if (decoded && !decoded->is_extern && decoded->body && (!direct || direct == decoded))
                indirect_function = decoded;
        }
    }
    if (strcmp(name, "panic") == 0){
        /* assert desugars to this in every layer: one argument
         * (the condition); false aborts the program. */
        if (count != 1)
            return EVAL_ARGUMENT_COUNT;
        double condition = 0.0;
        EvalStatus status = eval_node(expr->as.call.arguments[0], env, &condition, depth + 1);
        if (status != EVAL_OK)
            return status;
        if (condition == 0.0)
            return EVAL_PANIC;
        *result = condition;
        return EVAL_OK;
    }
    if (strcmp(name, "input") == 0){
        if (count != 0)
            return EVAL_ARGUMENT_COUNT;
        double value = 0.0;
        if (!read_input_double(&value))
            return EVAL_INVALID_NUMBER;
        if (!isfinite(value))
            return EVAL_MATH_ERROR;
        *result = value;
        return EVAL_OK;
    }
    if (strcmp(name, "ptr_add") == 0){
        if (count != 2)
            return EVAL_ARGUMENT_COUNT;
        double base = 0.0;
        double offset = 0.0;
        EvalStatus status = eval_node(expr->as.call.arguments[0], env, &base, depth + 1);
        if (status != EVAL_OK)
            return status;
        status = eval_node(expr->as.call.arguments[1], env, &offset, depth + 1);
        if (status != EVAL_OK)
            return status;
        *result = (double)((int64_t)base + (int64_t)offset);
        return EVAL_OK;
    }
    if (strcmp(name, "alloc") == 0 || strcmp(name, "free") == 0){
        if (count != 1)
            return EVAL_ARGUMENT_COUNT;
        double argument = 0.0;
        EvalStatus status = eval_node(expr->as.call.arguments[0], env, &argument, depth + 1);
        if (status != EVAL_OK)
            return status;
        if (strcmp(name, "free") == 0){
            /* Interpreter memory is bump-owned for the whole run:
             * free releases nothing (documented divergence; the
             * storage simply stays valid until the run ends). */
            *result = 0.0;
            return EVAL_OK;
        }
        int64_t size = (int64_t)argument;
        if (size <= 0){
            *result = 0.0;
            return EVAL_OK;
        }
        size_t address = environment_alloc_bytes((Environment *)env, (size_t)size);
        if (!address)
            return EVAL_OUT_OF_MEMORY;
        memset(env->memory->bytes + address, 0, (size_t)size);
        *result = (double)address;
        return EVAL_OK;
    }
    if (strcmp(name, "pow") == 0){
        if (count != 2)
            return EVAL_ARGUMENT_COUNT;
        double a, b;
        EvalStatus status = eval_node(expr->as.call.arguments[0], env, &a, depth + 1);
        if (status != EVAL_OK)
            return status;
        status = eval_node(expr->as.call.arguments[1], env, &b, depth + 1);
        if (status != EVAL_OK)
            return status;
        errno = 0;
        double value = pow(a, b);
        if (errno == EDOM || errno == ERANGE || !isfinite(value))
            return EVAL_MATH_ERROR;
        *result = value;
        return EVAL_OK;
    }
    for (size_t i = 0; i < sizeof(builtins) / sizeof(builtins[0]); i++){
        if (strcmp(name, builtins[i].name) == 0){
            if (count != 1)
                return EVAL_ARGUMENT_COUNT;
            double argument;
            EvalStatus status = eval_node(expr->as.call.arguments[0], env, &argument, depth + 1);
            if (status != EVAL_OK)
                return status;
            errno = 0;
            double value = builtins[i].function(argument);
            if (errno == EDOM || errno == ERANGE || !isfinite(value))
                return EVAL_MATH_ERROR;
            *result = value;
            return EVAL_OK;
        }
    }
    const FunctionEntry *function = indirect_function ? indirect_function : environment_get_function(env, name);
    if (!function)
        return EVAL_UNKNOWN_FUNCTION;
    if (function->is_extern || !function->body)
        return EVAL_INVALID_EXPRESSION;
    if (count != function->parameter_count)
        return EVAL_ARGUMENT_COUNT;
    Environment local;
    environment_init_scope(&local, function->closure);
    for (size_t i = 0; i < count; i++){
        NollTypeRef param_ref = function->parameter_types ? function->parameter_types[i] : noll_type_ref_scalar(NOLL_TYPE_INVALID);
        int param_is_agg = param_ref.kind == NOLL_TYPE_REF_ARRAY ||
            (param_ref.kind == NOLL_TYPE_REF_NOMINAL && noll_types_nominal(param_ref.nominal_id) &&
             (!noll_types_nominal(param_ref.nominal_id)->is_enum || noll_types_enum_tagged(param_ref.nominal_id)));
        if (param_is_agg){
            const Expr *arg_expr = expr->as.call.arguments[i];
            size_t source_address = 0;
            EvalStatus status;
            if (arg_expr->kind == EXPR_ARRAY_INIT){
                size_t psize = 0, palign = 0;
                if (!noll_type_ref_size_align(param_ref, &psize, &palign)){
                    environment_free(&local);
                    return EVAL_INVALID_EXPRESSION;
                }
                size_t alloc_size = (psize + 7) & ~(size_t)7;
                if (!alloc_size) alloc_size = 8;
                source_address = environment_alloc_bytes((Environment *)env, alloc_size);
                if (!source_address){
                    environment_free(&local);
                    return EVAL_OUT_OF_MEMORY;
                }
                memset(env->memory->bytes + source_address, 0, alloc_size);
                NollTypeRef elem_ref = param_ref.elem_nominal >= 0
                    ? noll_type_ref_nominal(param_ref.elem_nominal)
                    : noll_type_ref_scalar(param_ref.scalar);
                int elem_kind = ref_category_kind(elem_ref);
                size_t elem_size = 0, elem_align = 0;
                noll_type_ref_size_align(elem_ref, &elem_size, &elem_align);
                size_t stride = elem_size ? ((elem_size + 7) & ~(size_t)7) : 8;
                if (param_ref.elem_nominal < 0) stride = 8;
                for (size_t e = 0; e < arg_expr->as.array_init.element_count; e++){
                    const Expr *elem_expr = arg_expr->as.array_init.elements[e];
                    if (elem_ref.kind == NOLL_TYPE_REF_NOMINAL && !noll_types_nominal(elem_ref.nominal_id)->is_enum){
                        status = eval_struct_init_into((Environment *)env, source_address + e * stride, elem_ref.nominal_id, elem_expr, depth + 1);
                    } else {
                        double element = 0.0;
                        status = eval_node(elem_expr, env, &element, depth + 1);
                        if (status == EVAL_OK)
                            status = write_memory_value((Environment *)env, source_address + e * stride, elem_kind, element);
                    }
                    if (status != EVAL_OK){
                        environment_free(&local);
                        return status;
                    }
                }
            } else if (arg_expr->kind == EXPR_STRUCT_INIT || arg_expr->kind == EXPR_CALL || arg_expr->kind == EXPR_VARIANT_CTOR){
                double address_value = 0.0;
                status = eval_node(arg_expr, env, &address_value, depth + 1);
                if (status == EVAL_OK)
                    source_address = (size_t)(int64_t)address_value;
            } else {
                status = eval_object_address(arg_expr, (Environment *)env, &source_address, depth + 1);
            }
            if (status != EVAL_OK || !source_address){
                environment_free(&local);
                return status != EVAL_OK ? status : EVAL_INVALID_EXPRESSION;
            }
            size_t param_size = 0, param_align = 0;
            if (!noll_type_ref_size_align(param_ref, &param_size, &param_align) ||
                source_address + param_size > env->memory->used){
                environment_free(&local);
                return EVAL_INVALID_EXPRESSION;
            }
            size_t dst_address = 0;
            int stored;
            if (param_ref.kind == NOLL_TYPE_REF_NOMINAL){
                size_t units = (param_size + 7) / 8;
                if (!units) units = 1;
                stored = environment_set_object(&local, function->parameters[i], param_ref.nominal_id, units);
            } else {
                NollTypeRef elem_ref = param_ref.elem_nominal >= 0
                    ? noll_type_ref_nominal(param_ref.elem_nominal)
                    : noll_type_ref_scalar(param_ref.scalar);
                stored = environment_set_array(&local, function->parameters[i], ref_category_kind(elem_ref), param_ref.array_length);
            }
            if (!stored){
                environment_free(&local);
                return EVAL_OUT_OF_MEMORY;
            }
            if (environment_entry_info(&local, function->parameters[i], &(int){0}, &(int){0}, &(size_t){0}, &dst_address, &(int){0}) < 0 || !dst_address){
                environment_free(&local);
                return EVAL_INVALID_EXPRESSION;
            }
            memcpy(local.memory->bytes + dst_address, env->memory->bytes + source_address, param_size);
            continue;
        }
        double argument;
        EvalStatus status = eval_node(expr->as.call.arguments[i], env, &argument, depth + 1);
        if (status != EVAL_OK){
            environment_free(&local);
            return status;
        }
        int stored;
        if (param_ref.kind == NOLL_TYPE_REF_POINTER)
            stored = environment_set_ptr(&local, function->parameters[i], (size_t)(int64_t)argument, scalar_kind_of(param_ref.scalar));
        else if (ref_is_scalar(param_ref, NOLL_TYPE_BOOL))
            stored = environment_set_bool(&local, function->parameters[i], argument != 0.0);
        else if (ref_is_scalar(param_ref, NOLL_TYPE_CHAR))
            stored = environment_set_int(&local, function->parameters[i], (int64_t)trunc_to_width(argument, 8, 0));
        else if (ref_is_scalar(param_ref, NOLL_TYPE_I64) || ref_is_scalar(param_ref, NOLL_TYPE_I32))
            stored = environment_set_int(&local, function->parameters[i], (int64_t)argument);
        else
            stored = environment_set(&local, function->parameters[i], argument);
        if (!stored){
            environment_free(&local);
            return EVAL_OUT_OF_MEMORY;
        }
    }
    int saved_try_nominal = eval_try_return_nominal;
    eval_try_return_nominal = function->return_type.kind == NOLL_TYPE_REF_NOMINAL
        ? function->return_type.nominal_id : -1;
    EvalStatus status = eval_statement_node(function->body, &local, result, depth);
    eval_try_return_nominal = saved_try_nominal;
    environment_free(&local);
    if (status == EVAL_RETURN){
        if (ref_is_scalar(function->return_type, NOLL_TYPE_CHAR))
            *result = trunc_to_width(*result, 8, 0);
        else if (ref_is_scalar(function->return_type, NOLL_TYPE_I64) || ref_is_scalar(function->return_type, NOLL_TYPE_I32))
            *result = (double)(int64_t)*result;
        else if (ref_is_scalar(function->return_type, NOLL_TYPE_BOOL))
            *result = *result != 0.0 ? 1.0 : 0.0;
        return EVAL_OK;
    }
    return status;
}

static EvalStatus eval_node(const Expr *expr, const Environment *env, double *result, unsigned depth){
    if (!expr)
        return EVAL_INVALID_EXPRESSION;
    if (depth > MAX_EVAL_DEPTH)
        return EVAL_RECURSION_LIMIT;
    switch (expr->kind){
    case EXPR_NUMBER: {
        char *end;
        errno = 0;
        double value = strtod(expr->as.number.lexeme, &end);
        if (end == expr->as.number.lexeme || *end != '\0' || errno == ERANGE || !isfinite(value))
            return EVAL_INVALID_NUMBER;
        *result = value;
        return EVAL_OK;
    }
    case EXPR_BOOL:
        *result = expr->as.boolean.value ? 1.0 : 0.0;
        return EVAL_OK;
    case EXPR_NULL:
        *result = 0.0;
        return EVAL_OK;
    case EXPR_CHAR:
        *result = (double)(int8_t)expr->as.character.value;
        return EVAL_OK;
    case EXPR_STRING: {
        size_t address = environment_alloc_bytes((Environment *)env, expr->as.str.length + 1);
        if (!address)
            return EVAL_OUT_OF_MEMORY;
        if (expr->as.str.length &&
            !environment_mem_write(env, address, expr->as.str.bytes, expr->as.str.length))
            return EVAL_INVALID_EXPRESSION;
        unsigned char terminator = 0;
        if (!environment_mem_write(env, address + expr->as.str.length, &terminator, 1))
            return EVAL_INVALID_EXPRESSION;
        *result = (double)address;
        return EVAL_OK;
    }
    case EXPR_ARRAY_INIT:
        return EVAL_INVALID_EXPRESSION;
    case EXPR_VARIANT_CTOR: {
        const NollNominal *entry = noll_types_nominal(expr->as.variant_ctor.nominal_id);
        if (!entry || !entry->is_enum)
            return EVAL_INVALID_EXPRESSION;
        const NollField *variant = noll_types_field(expr->as.variant_ctor.nominal_id,
            expr->as.variant_ctor.variant, strlen(expr->as.variant_ctor.variant));
        if (!variant)
            return EVAL_INVALID_EXPRESSION;
        if (!noll_types_enum_tagged(expr->as.variant_ctor.nominal_id)){
            if (variant->payload_count || expr->as.variant_ctor.argument_count)
                return EVAL_INVALID_EXPRESSION;
            *result = (double)variant->discriminant;
            return EVAL_OK;
        }
        if (!noll_types_layout(expr->as.variant_ctor.nominal_id))
            return EVAL_INVALID_EXPRESSION;
        entry = noll_types_nominal(expr->as.variant_ctor.nominal_id);
        size_t units = (entry->size + 7) / 8;
        if (!units)
            units = 1;
        size_t address = environment_alloc_bytes((Environment *)env, units * 8);
        if (!address)
            return EVAL_OUT_OF_MEMORY;
        memset(env->memory->bytes + address, 0, units * 8);
        {
            int64_t tag = variant->discriminant;
            if (!environment_mem_write(env, address, &tag, sizeof(tag)))
                return EVAL_INVALID_EXPRESSION;
        }
        size_t variant_index = (size_t)(variant - entry->fields);
        for (size_t i = 0; i < variant->payload_count; i++){
            NollTypeRef payload = variant->payload_types[i];
            size_t poff = 0;
            if (!noll_types_enum_payload_offset(expr->as.variant_ctor.nominal_id, variant_index, i, &poff))
                return EVAL_INVALID_EXPRESSION;
            const Expr *arg_expr = expr->as.variant_ctor.arguments[i];
            int payload_is_agg = payload.kind == NOLL_TYPE_REF_ARRAY ||
                (payload.kind == NOLL_TYPE_REF_NOMINAL && noll_types_nominal(payload.nominal_id) && !noll_types_nominal(payload.nominal_id)->is_enum);
            if (payload_is_agg){
                size_t src_address = 0;
                EvalStatus status;
                if (arg_expr->kind == EXPR_VARIANT_CTOR || arg_expr->kind == EXPR_CALL || arg_expr->kind == EXPR_STRUCT_INIT){
                    double addr_value = 0.0;
                    status = eval_node(arg_expr, env, &addr_value, depth + 1);
                    if (status == EVAL_OK)
                        src_address = (size_t)(int64_t)addr_value;
                } else {
                    status = eval_object_address(arg_expr, (Environment *)env, &src_address, depth + 1);
                }
                if (status != EVAL_OK || !src_address)
                    return status != EVAL_OK ? status : EVAL_INVALID_EXPRESSION;
                size_t payload_size = 0, payload_align = 0;
                if (!noll_type_ref_size_align(payload, &payload_size, &payload_align) ||
                    src_address + payload_size > env->memory->used ||
                    address + poff + payload_size > env->memory->used)
                    return EVAL_INVALID_EXPRESSION;
                memcpy(env->memory->bytes + address + poff, env->memory->bytes + src_address, payload_size);
            } else {
                double value = 0.0;
                EvalStatus status = eval_node(arg_expr, env, &value, depth + 1);
                if (status != EVAL_OK)
                    return status;
                status = write_memory_value(env, address + poff, ref_category_kind(payload), value);
                if (status != EVAL_OK)
                    return status;
            }
        }
        *result = (double)address;
        return EVAL_OK;
    }
    case EXPR_TRY: {
        const Expr *operand = expr->as.try_expr.operand;
        int nominal_id = -1;
        if (operand->kind == EXPR_VARIANT_CTOR)
            nominal_id = operand->as.variant_ctor.nominal_id;
        else if (operand->kind == EXPR_CALL){
            const FunctionEntry *callee = environment_get_function(env, operand->as.call.name);
            if (callee && callee->return_type.kind == NOLL_TYPE_REF_NOMINAL)
                nominal_id = callee->return_type.nominal_id;
        }
        if (nominal_id < 0)
            expr_nominal_type(operand, env, &nominal_id);
        const NollNominal *entry = nominal_id >= 0 ? noll_types_nominal(nominal_id) : NULL;
        if (!entry || !entry->is_enum || !noll_types_enum_tagged(nominal_id))
            return EVAL_INVALID_EXPRESSION;
        const NollField *ok_variant = noll_types_field(nominal_id, "Ok", 2);
        const NollField *err_variant = noll_types_field(nominal_id, "Err", 3);
        if (!ok_variant || !err_variant || ok_variant->payload_count != 1 || err_variant->payload_count != 1 ||
            eval_try_return_nominal < 0)
            return EVAL_INVALID_EXPRESSION;
        size_t base_address = 0;
        if (operand->kind == EXPR_VARIANT_CTOR || operand->kind == EXPR_CALL){
            double addr_value = 0.0;
            EvalStatus status = eval_node(operand, env, &addr_value, depth + 1);
            if (status != EVAL_OK)
                return status;
            base_address = (size_t)(int64_t)addr_value;
        } else if (operand->kind == EXPR_SYMBOL &&
                   environment_entry_nominal(env, operand->as.symbol.name) < 0){
            double addr_value = 0.0;
            EvalStatus status = eval_node(operand, env, &addr_value, depth + 1);
            if (status != EVAL_OK)
                return status;
            base_address = (size_t)(int64_t)addr_value;
        } else {
            EvalStatus status = eval_object_address(operand, (Environment *)env, &base_address, depth + 1);
            if (status != EVAL_OK)
                return status;
        }
        int64_t disc = 0;
        if (!base_address || !environment_mem_read(env, base_address, &disc, sizeof(disc)))
            return EVAL_INVALID_EXPRESSION;
        size_t ok_index = (size_t)(ok_variant - entry->fields);
        size_t err_index = (size_t)(err_variant - entry->fields);
        if (disc == ok_variant->discriminant){
            size_t poff = 0;
            if (!noll_types_enum_payload_offset(nominal_id, ok_index, 0, &poff))
                return EVAL_INVALID_EXPRESSION;
            NollTypeRef payload = ok_variant->payload_types[0];
            int payload_is_agg = payload.kind == NOLL_TYPE_REF_ARRAY ||
                (payload.kind == NOLL_TYPE_REF_NOMINAL && noll_types_nominal(payload.nominal_id) &&
                 (!noll_types_nominal(payload.nominal_id)->is_enum || noll_types_enum_tagged(payload.nominal_id)));
            if (payload_is_agg){
                size_t psize = 0, palign = 0;
                if (!noll_type_ref_size_align(payload, &psize, &palign))
                    return EVAL_INVALID_EXPRESSION;
                size_t units = (psize + 7) / 8;
                if (!units) units = 1;
                size_t copy_address = environment_alloc_bytes((Environment *)env, units * 8);
                if (!copy_address)
                    return EVAL_OUT_OF_MEMORY;
                memset(env->memory->bytes + copy_address, 0, units * 8);
                if (base_address + poff + psize > env->memory->used)
                    return EVAL_INVALID_EXPRESSION;
                memcpy(env->memory->bytes + copy_address, env->memory->bytes + base_address + poff, psize);
                *result = (double)copy_address;
                return EVAL_OK;
            }
            return read_memory_value(env, base_address + poff, ref_category_kind(payload), result);
        }
        if (disc != err_variant->discriminant)
            return EVAL_INVALID_EXPRESSION;
        {
            const NollNominal *return_entry = noll_types_nominal(eval_try_return_nominal);
            const NollField *return_err = return_entry
                ? noll_types_field(eval_try_return_nominal, "Err", 3) : NULL;
            if (!return_entry || !return_err || return_err->payload_count != 1 ||
                !noll_types_layout(eval_try_return_nominal))
                return EVAL_INVALID_EXPRESSION;
            return_entry = noll_types_nominal(eval_try_return_nominal);
            size_t units = (return_entry->size + 7) / 8;
            if (!units)
                units = 1;
            size_t address = environment_alloc_bytes((Environment *)env, units * 8);
            if (!address)
                return EVAL_OUT_OF_MEMORY;
            memset(env->memory->bytes + address, 0, units * 8);
            int64_t tag = return_err->discriminant;
            if (!environment_mem_write(env, address, &tag, sizeof(tag)))
                return EVAL_INVALID_EXPRESSION;
            size_t src_off = 0;
            size_t dst_off = 0;
            if (!noll_types_enum_payload_offset(nominal_id, err_index, 0, &src_off) ||
                !noll_types_enum_payload_offset(eval_try_return_nominal, (size_t)(return_err - return_entry->fields), 0, &dst_off))
                return EVAL_INVALID_EXPRESSION;
            NollTypeRef src_payload = err_variant->payload_types[0];
            NollTypeRef dst_payload = return_err->payload_types[0];
            int src_is_agg = src_payload.kind == NOLL_TYPE_REF_ARRAY ||
                (src_payload.kind == NOLL_TYPE_REF_NOMINAL && noll_types_nominal(src_payload.nominal_id) &&
                 (!noll_types_nominal(src_payload.nominal_id)->is_enum || noll_types_enum_tagged(src_payload.nominal_id)));
            if (src_is_agg){
                size_t psize = 0, palign = 0;
                if (!noll_type_ref_size_align(src_payload, &psize, &palign) ||
                    base_address + src_off + psize > env->memory->used)
                    return EVAL_INVALID_EXPRESSION;
                memcpy(env->memory->bytes + address + dst_off, env->memory->bytes + base_address + src_off, psize);
            } else {
                double pvalue = 0.0;
                EvalStatus status = read_memory_value(env, base_address + src_off, ref_category_kind(src_payload), &pvalue);
                if (status != EVAL_OK)
                    return status;
                status = write_memory_value(env, address + dst_off, ref_category_kind(dst_payload), pvalue);
                if (status != EVAL_OK)
                    return status;
            }
            *result = (double)address;
            return EVAL_RETURN;
        }
    }
    case EXPR_MATCH: {
        int nominal_id = -1;
        if (expr->as.match.scrutinee->kind == EXPR_VARIANT_CTOR)
            nominal_id = expr->as.match.scrutinee->as.variant_ctor.nominal_id;
        else
            expr_nominal_type(expr->as.match.scrutinee, env, &nominal_id);
        if (nominal_id < 0){
            /* Unannotated lets lose nominal identity in the
             * evaluator; recover it from the first arm pattern. */
            for (size_t ai = 0; ai < expr->as.match.arm_count; ai++){
                if (!expr->as.match.arms[ai].wildcard){
                    nominal_id = expr->as.match.arms[ai].nominal_id;
                    break;
                }
            }
        }
        const NollNominal *entry = nominal_id >= 0 ? noll_types_nominal(nominal_id) : NULL;
        if (!entry || !entry->is_enum)
            return EVAL_INVALID_EXPRESSION;
        int tagged = noll_types_enum_tagged(nominal_id);
        int64_t disc = 0;
        size_t base_address = 0;
        if (tagged){
            int plain_symbol = expr->as.match.scrutinee->kind == EXPR_SYMBOL &&
                environment_entry_nominal(env, expr->as.match.scrutinee->as.symbol.name) < 0;
            if (plain_symbol || expr->as.match.scrutinee->kind == EXPR_VARIANT_CTOR || expr->as.match.scrutinee->kind == EXPR_CALL){
                double addr_value = 0.0;
                EvalStatus status = eval_node(expr->as.match.scrutinee, env, &addr_value, depth + 1);
                if (status != EVAL_OK)
                    return status;
                base_address = (size_t)(int64_t)addr_value;
            } else {
                EvalStatus status = eval_object_address(expr->as.match.scrutinee, (Environment *)env, &base_address, depth + 1);
                if (status != EVAL_OK){
                    /* Unannotated lets store the constructor address
                     * as a plain value; fall back to evaluating it. */
                    double addr_value = 0.0;
                    status = eval_node(expr->as.match.scrutinee, env, &addr_value, depth + 1);
                    if (status != EVAL_OK)
                        return status;
                    base_address = (size_t)(int64_t)addr_value;
                }
            }
            if (!base_address || !environment_mem_read(env, base_address, &disc, sizeof(disc)))
                return EVAL_INVALID_EXPRESSION;
        } else {
            double value = 0.0;
            EvalStatus status = eval_node(expr->as.match.scrutinee, env, &value, depth + 1);
            if (status != EVAL_OK)
                return status;
            disc = (int64_t)value;
        }
        for (size_t a = 0; a < expr->as.match.arm_count; a++){
            const MatchArm *arm = &expr->as.match.arms[a];
            const NollField *variant = NULL;
            size_t variant_index = 0;
            if (!arm->wildcard){
                if (arm->nominal_id != nominal_id)
                    continue;
                variant = noll_types_field(nominal_id, arm->variant, strlen(arm->variant));
                if (!variant || variant->discriminant != disc)
                    continue;
                variant_index = (size_t)(variant - entry->fields);
            }
            Environment local;
            environment_init_scope(&local, env);
            EvalStatus status = EVAL_OK;
            if (variant){
                for (size_t b = 0; b < arm->binding_count && status == EVAL_OK; b++){
                    if (strcmp(arm->bindings[b], "_") == 0)
                        continue;
                    NollTypeRef payload = variant->payload_types[b];
                    size_t poff = 0;
                    if (!noll_types_enum_payload_offset(nominal_id, variant_index, b, &poff)){
                        status = EVAL_INVALID_EXPRESSION;
                        break;
                    }
                    int payload_is_agg = payload.kind == NOLL_TYPE_REF_ARRAY ||
                        (payload.kind == NOLL_TYPE_REF_NOMINAL && noll_types_nominal(payload.nominal_id) && !noll_types_nominal(payload.nominal_id)->is_enum);
                    if (payload_is_agg){
                        size_t payload_size = 0, payload_align = 0;
                        if (!noll_type_ref_size_align(payload, &payload_size, &payload_align)){
                            status = EVAL_INVALID_EXPRESSION;
                            break;
                        }
                        if (payload.kind == NOLL_TYPE_REF_NOMINAL){
                            size_t units = (payload_size + 7) / 8;
                            if (!units) units = 1;
                            if (!environment_set_object(&local, arm->bindings[b], payload.nominal_id, units)){
                                status = EVAL_OUT_OF_MEMORY;
                                break;
                            }
                        } else {
                            NollTypeRef elem_ref = payload.elem_nominal >= 0
                                ? noll_type_ref_nominal(payload.elem_nominal)
                                : noll_type_ref_scalar(payload.scalar);
                            if (!environment_set_array(&local, arm->bindings[b], ref_category_kind(elem_ref), payload.array_length)){
                                status = EVAL_OUT_OF_MEMORY;
                                break;
                            }
                        }
                        size_t dst_address = 0;
                        if (environment_entry_info(&local, arm->bindings[b], &(int){0}, &(int){0}, &(size_t){0}, &dst_address, &(int){0}) < 0 || !dst_address){
                            status = EVAL_INVALID_EXPRESSION;
                            break;
                        }
                        if (base_address + poff + payload_size > env->memory->used){
                            status = EVAL_INVALID_EXPRESSION;
                            break;
                        }
                        memcpy(local.memory->bytes + dst_address, env->memory->bytes + base_address + poff, payload_size);
                    } else {
                        double pvalue = 0.0;
                        int kind = ref_category_kind(payload);
                        status = read_memory_value(env, base_address + poff, kind, &pvalue);
                        if (status != EVAL_OK)
                            break;
                        int stored;
                        if (kind == 2)
                            stored = environment_set_bool(&local, arm->bindings[b], pvalue != 0.0);
                        else if (kind == 1 || kind == 3 || kind == 4)
                            stored = environment_set_int(&local, arm->bindings[b], (int64_t)pvalue);
                        else
                            stored = environment_set(&local, arm->bindings[b], pvalue);
                        if (!stored){
                            status = EVAL_OUT_OF_MEMORY;
                            break;
                        }
                    }
                }
            }
            if (status == EVAL_OK)
                status = eval_node(arm->result, &local, result, depth + 1);
            environment_free(&local);
            return status;
        }
        return EVAL_INVALID_EXPRESSION;
    }
    case EXPR_INDEX: {
        size_t address = 0;
        int kind = 0;
        EvalStatus status = eval_index_address(expr, (Environment *)env, &address, &kind, depth);
        if (status != EVAL_OK)
            return status;
        return read_memory_value((Environment *)env, address, kind, result);
    }
    case EXPR_FIELD: {
        if (expr->as.field.base->kind == EXPR_SYMBOL){
            const char *base_name = expr->as.field.base->as.symbol.name;
            if (environment_entry_info(env, base_name, &(int){0}, &(int){0}, &(size_t){0}, &(size_t){0}, &(int){0}) < 0){
                int nominal_id = noll_types_find(base_name, strlen(base_name));
                const NollNominal *entry = nominal_id >= 0 ? noll_types_nominal(nominal_id) : NULL;
                if (entry && entry->is_enum){
                    const NollField *variant = noll_types_field(nominal_id, expr->as.field.field, strlen(expr->as.field.field));
                    if (!variant)
                        return EVAL_UNDEFINED_SYMBOL;
                    if (noll_types_enum_tagged(nominal_id)){
                        if (!noll_types_layout(nominal_id))
                            return EVAL_INVALID_EXPRESSION;
                        entry = noll_types_nominal(nominal_id);
                        size_t units = (entry->size + 7) / 8;
                        if (!units)
                            units = 1;
                        size_t address = environment_alloc_bytes((Environment *)env, units * 8);
                        if (!address)
                            return EVAL_OUT_OF_MEMORY;
                        memset(env->memory->bytes + address, 0, units * 8);
                        int64_t tag = variant->discriminant;
                        if (!environment_mem_write(env, address, &tag, sizeof(tag)))
                            return EVAL_INVALID_EXPRESSION;
                        *result = (double)address;
                        return EVAL_OK;
                    }
                    *result = (double)variant->discriminant;
                    return EVAL_OK;
                }
            }
        }
        {
            size_t address = 0;
            EvalStatus status = eval_object_address(expr, (Environment *)env, &address, depth);
            if (status != EVAL_OK)
                return status;
            int nominal_id = -1;
            if (!expr_nominal_type(expr->as.field.base, env, &nominal_id))
                return EVAL_INVALID_EXPRESSION;
            const NollField *field = noll_types_field(nominal_id, expr->as.field.field, strlen(expr->as.field.field));
            if (!field)
                return EVAL_INVALID_EXPRESSION;
            if (field->type.kind == NOLL_TYPE_REF_NOMINAL && noll_types_enum_tagged(field->type.nominal_id)){
                *result = (double)address;
                return EVAL_OK;
            }
            if (field->type.kind == NOLL_TYPE_REF_ARRAY ||
                (field->type.kind == NOLL_TYPE_REF_NOMINAL && !noll_types_nominal(field->type.nominal_id)->is_enum))
                return EVAL_INVALID_EXPRESSION;
            return read_memory_value((Environment *)env, address, ref_category_kind(field->type), result);
        }
    }
    case EXPR_STRUCT_INIT: {
        const NollNominal *entry = noll_types_nominal(expr->as.struct_init.nominal_id);
        if (!entry || entry->is_enum || !noll_types_layout(expr->as.struct_init.nominal_id))
            return EVAL_INVALID_EXPRESSION;
        entry = noll_types_nominal(expr->as.struct_init.nominal_id);
        size_t units = (entry->size + 7) / 8;
        if (!units)
            units = 1;
        size_t address = environment_alloc_bytes((Environment *)env, units * 8);
        if (!address)
            return EVAL_OUT_OF_MEMORY;
        EvalStatus status = eval_struct_init_into((Environment *)env, address, expr->as.struct_init.nominal_id, expr, depth);
        if (status != EVAL_OK)
            return status;
        *result = (double)address;
        return EVAL_OK;
    }
    case EXPR_SIZEOF: {
        size_t size = 0;
        size_t alignment = 0;
        if (!noll_type_ref_size_align(expr->as.type_size.type, &size, &alignment))
            return EVAL_INVALID_EXPRESSION;
        if (expr->as.type_size.mode == 0){
            *result = (double)size;
        } else if (expr->as.type_size.mode == 1){
            *result = (double)alignment;
        } else {
            if (expr->as.type_size.type.nominal_id < 0)
                return EVAL_INVALID_EXPRESSION;
            const NollField *field = noll_types_field(expr->as.type_size.type.nominal_id,
                expr->as.type_size.field_name, strlen(expr->as.type_size.field_name));
            if (!field)
                return EVAL_INVALID_EXPRESSION;
            *result = (double)field->offset;
        }
        return EVAL_OK;
    }
    case EXPR_SYMBOL: {
        size_t array_length = 0;
        int kind = 0;
        int ptr_kind = 0;
        size_t address = 0;
        int elem_kind = 0;
        int found = environment_entry_info(env, expr->as.symbol.name, &kind, &ptr_kind, &array_length, &address, &elem_kind);
        if (found < 0){
            if (environment_function_value(env, expr->as.symbol.name, result))
                return EVAL_OK;
            return EVAL_UNDEFINED_SYMBOL;
        }
        if (array_length)
            return EVAL_INVALID_EXPRESSION;
        if (!environment_get(env, expr->as.symbol.name, result))
            return EVAL_UNDEFINED_SYMBOL;
        return EVAL_OK;
    }
    case EXPR_UNARY: {
        if (expr->as.unary.op == UNARY_ADDR){
            const Expr *operand = expr->as.unary.operand;
            if (operand->kind == EXPR_SYMBOL){
                size_t address = 0;
                int kind = 0;
                int ptr_kind = 0;
                size_t length = 0;
                int elem_kind = 0;
                if (environment_entry_info(env, operand->as.symbol.name, &kind, &ptr_kind, &length, &address, &elem_kind) < 0)
                    return EVAL_UNDEFINED_SYMBOL;
                if (!address)
                    return EVAL_INVALID_EXPRESSION;
                *result = (double)address;
                return EVAL_OK;
            }
            if (operand->kind == EXPR_INDEX){
                size_t address = 0;
                int kind = 0;
                EvalStatus status = eval_index_address(operand, (Environment *)env, &address, &kind, depth);
                if (status != EVAL_OK)
                    return status;
                *result = (double)address;
                return EVAL_OK;
            }
            if (operand->kind == EXPR_UNARY && operand->as.unary.op == UNARY_DEREF)
                return eval_node(operand->as.unary.operand, env, result, depth + 1);
            if (operand->kind == EXPR_FIELD){
                size_t address = 0;
                EvalStatus status = eval_object_address(operand, (Environment *)env, &address, depth);
                if (status != EVAL_OK)
                    return status;
                *result = (double)address;
                return EVAL_OK;
            }
            return EVAL_INVALID_EXPRESSION;
        }
        if (expr->as.unary.op == UNARY_DEREF){
            int kind = 0;
            if (!expr_pointee_kind(expr->as.unary.operand, env, &kind))
                return EVAL_INVALID_EXPRESSION;
            double pointer_value = 0.0;
            EvalStatus status = eval_node(expr->as.unary.operand, env, &pointer_value, depth + 1);
            if (status != EVAL_OK)
                return status;
            return read_memory_value((Environment *)env, (size_t)(int64_t)pointer_value, kind, result);
        }
        double value;
        EvalStatus status = eval_node(expr->as.unary.operand, env, &value, depth + 1);
        if (status == EVAL_RETURN){
            *result = value;
            return status;
        }
        if (status != EVAL_OK)
            return status;
        if (expr->as.unary.op == UNARY_NEGATIVE && expr_is_typed_int(expr->as.unary.operand, env)){
            int64_t operand = 0;
            status = int_operand_value(expr->as.unary.operand, env, value, &operand);
            if (status != EVAL_OK)
                return status;
            *result = (double)(int64_t)(0ULL - (uint64_t)operand);
            return EVAL_OK;
        }
        if (expr->as.unary.op == UNARY_NEGATIVE && expr_is_int_literal_like(expr->as.unary.operand)){
            int64_t result_int = 0;
            status = eval_int_exact(expr, env, &result_int);
            if (status == EVAL_OK){
                *result = (double)result_int;
                return EVAL_OK;
            }
            if (status != EVAL_INVALID_EXPRESSION)
                return status;
        }
        if (expr->as.unary.op == UNARY_NEGATIVE)
            value = -value;
        else if (expr->as.unary.op == UNARY_NOT)
            value = value == 0.0 ? 1.0 : 0.0;
        if (!isfinite(value))
            return EVAL_MATH_ERROR;
        *result = value;
        return EVAL_OK;
    }
    case EXPR_BINARY: {
        double left, right;
        EvalStatus status = eval_node(expr->as.binary.left, env, &left, depth + 1);
        if (status == EVAL_RETURN){
            *result = left;
            return status;
        }
        if (status != EVAL_OK)
            return status;
        if (expr->as.binary.op == BINARY_AND && left == 0.0){
            *result = 0.0;
            return EVAL_OK;
        }
        if (expr->as.binary.op == BINARY_OR && left != 0.0){
            *result = 1.0;
            return EVAL_OK;
        }
        status = eval_node(expr->as.binary.right, env, &right, depth + 1);
        if (status != EVAL_OK)
            return status;
        if (int_mode_for_binary(expr, env) &&
            expr->as.binary.op != BINARY_AND && expr->as.binary.op != BINARY_OR &&
            expr->as.binary.op != BINARY_POW){
            int64_t ileft = 0;
            int64_t iright = 0;
            status = int_operand_value(expr->as.binary.left, env, left, &ileft);
            if (status != EVAL_OK)
                return status;
            status = int_operand_value(expr->as.binary.right, env, right, &iright);
            if (status != EVAL_OK)
                return status;
            int64_t ivalue = 0;
            switch (expr->as.binary.op){
            case BINARY_ADD: ivalue = (int64_t)((uint64_t)ileft + (uint64_t)iright); break;
            case BINARY_SUB: ivalue = (int64_t)((uint64_t)ileft - (uint64_t)iright); break;
            case BINARY_MUL: ivalue = (int64_t)((uint64_t)ileft * (uint64_t)iright); break;
            case BINARY_DIV:
                if (iright == 0)
                    return EVAL_DIVISION_BY_ZERO;
                if (ileft == INT64_MIN && iright == -1)
                    return EVAL_MATH_ERROR;
                ivalue = ileft / iright;
                break;
            case BINARY_MOD:
                if (iright == 0)
                    return EVAL_DIVISION_BY_ZERO;
                ivalue = iright == -1 ? 0 : ileft % iright;
                break;
            case BINARY_EQ: ivalue = ileft == iright ? 1 : 0; break;
            case BINARY_NE: ivalue = ileft != iright ? 1 : 0; break;
            case BINARY_LT: ivalue = ileft < iright ? 1 : 0; break;
            case BINARY_LE: ivalue = ileft <= iright ? 1 : 0; break;
            case BINARY_GT: ivalue = ileft > iright ? 1 : 0; break;
            case BINARY_GE: ivalue = ileft >= iright ? 1 : 0; break;
            default: return EVAL_INVALID_EXPRESSION;
            }
            *result = (double)ivalue;
            return EVAL_OK;
        }
        double value;
        switch (expr->as.binary.op){
        case BINARY_ADD:
            value = left + right;
            break;
        case BINARY_SUB:
            value = left - right;
            break;
        case BINARY_MUL:
            value = left * right;
            break;
        case BINARY_DIV:
            if (right == 0.0)
                return EVAL_DIVISION_BY_ZERO;
            value = left / right;
            break;
        case BINARY_MOD:
            return EVAL_INVALID_EXPRESSION;
        case BINARY_POW:
            errno = 0;
            value = pow(left, right);
            if (errno == EDOM || errno == ERANGE)
                return EVAL_MATH_ERROR;
            break;
        case BINARY_EQ:
            value = left == right ? 1.0 : 0.0;
            break;
        case BINARY_NE:
            value = left != right ? 1.0 : 0.0;
            break;
        case BINARY_LT:
            value = left < right ? 1.0 : 0.0;
            break;
        case BINARY_LE:
            value = left <= right ? 1.0 : 0.0;
            break;
        case BINARY_GT:
            value = left > right ? 1.0 : 0.0;
            break;
        case BINARY_GE:
            value = left >= right ? 1.0 : 0.0;
            break;
        case BINARY_AND:
            value = left != 0.0 && right != 0.0 ? 1.0 : 0.0;
            break;
        case BINARY_OR:
            value = left != 0.0 || right != 0.0 ? 1.0 : 0.0;
            break;
        default:
            return EVAL_INVALID_EXPRESSION;
        }
        if (!isfinite(value))
            return EVAL_MATH_ERROR;
        *result = value;
        return EVAL_OK;
    }
    case EXPR_CALL:
        return eval_call(expr, env, result, depth + 1);
    }
    return EVAL_INVALID_EXPRESSION;
}

EvalStatus eval_expression(const Expr *expr, const Environment *env, double *result){
    if (!result || !env)
        return EVAL_INVALID_EXPRESSION;
    return eval_node(expr, env, result, 0);
}

static EvalStatus eval_statement_node(const Stmt *stmt, Environment *env, double *result, unsigned depth);
EvalStatus eval_statement(const Stmt *stmt, Environment *env, double *result){
    loop_iterations = 0;
    return eval_statement_node(stmt, env, result, 0);
}
static EvalStatus eval_statement_node(const Stmt *stmt, Environment *env, double *result, unsigned depth){
    if (!stmt || !env || !result)
        return EVAL_INVALID_EXPRESSION;
    if (depth > MAX_STMT_DEPTH)
        return EVAL_RECURSION_LIMIT;
    switch (stmt->kind){
    case STMT_EXPRESSION:
        return eval_node(stmt->as.expression, env, result, depth);
    case STMT_LET: {
        NollTypeRef declared = stmt->as.let.type;
        if (declared.kind == NOLL_TYPE_REF_NOMINAL &&
            noll_types_nominal(declared.nominal_id) &&
            (!noll_types_nominal(declared.nominal_id)->is_enum || noll_types_enum_tagged(declared.nominal_id))){
            const NollNominal *entry = noll_types_nominal(declared.nominal_id);
            if (!entry || !noll_types_layout(declared.nominal_id))
                return EVAL_INVALID_EXPRESSION;
            entry = noll_types_nominal(declared.nominal_id);
            size_t units = (entry->size + 7) / 8;
            if (!units)
                units = 1;
            if (!environment_set_object(env, stmt->as.let.name, declared.nominal_id, units))
                return EVAL_OUT_OF_MEMORY;
            size_t address = 0;
            int kind = 0;
            int ptr_kind = 0;
            size_t length = 0;
            int elem_kind = 0;
            if (environment_entry_info(env, stmt->as.let.name, &kind, &ptr_kind, &length, &address, &elem_kind) < 0 || !address){
                return EVAL_INVALID_EXPRESSION;
            }
            EvalStatus status = eval_struct_init_into(env, address, declared.nominal_id, stmt->as.let.initializer, depth);
            if (status != EVAL_OK)
                return status;
            *result = 0.0;
            return EVAL_OK;
        }
        if (declared.kind == NOLL_TYPE_REF_ARRAY){
            const Expr *init = stmt->as.let.initializer;
            if (init->kind != EXPR_ARRAY_INIT || init->as.array_init.element_count != declared.array_length)
                return EVAL_INVALID_EXPRESSION;
            int elem_kind = scalar_kind_of(declared.scalar);
            if (!environment_set_array(env, stmt->as.let.name, elem_kind, declared.array_length))
                return EVAL_OUT_OF_MEMORY;
            int kind = 0;
            int ptr_kind = 0;
            size_t length = 0;
            size_t address = 0;
            int stored_elem = 0;
            if (environment_entry_info(env, stmt->as.let.name, &kind, &ptr_kind, &length, &address, &stored_elem) < 0 || !address)
                return EVAL_INVALID_EXPRESSION;
            for (size_t i = 0; i < declared.array_length; i++){
                double element = 0.0;
                EvalStatus status = eval_node(init->as.array_init.elements[i], env, &element, depth);
                if (status != EVAL_OK)
                    return status;
                status = write_memory_value(env, address + i * 8, elem_kind, element);
                if (status != EVAL_OK)
                    return status;
            }
            *result = 0.0;
            return EVAL_OK;
        }
        if (stmt->as.let.initializer->kind == EXPR_ARRAY_INIT)
            return EVAL_INVALID_EXPRESSION;
        double value;
        EvalStatus status = eval_node(stmt->as.let.initializer, env, &value, depth);
        if (status == EVAL_RETURN){
            *result = value;
            return status;
        }
        if (status != EVAL_OK)
            return status;
        if (declared.kind == NOLL_TYPE_REF_POINTER){
            int stored = declared.pointee_nominal >= 0
                ? environment_set_ptr_nominal(env, stmt->as.let.name, (size_t)(int64_t)value, scalar_kind_of(declared.pointee_nominal >= 0 ? NOLL_TYPE_I64 : declared.scalar), declared.pointee_nominal)
                : environment_set_ptr(env, stmt->as.let.name, (size_t)(int64_t)value, scalar_kind_of(declared.scalar));
            if (!stored)
                return EVAL_OUT_OF_MEMORY;
            *result = value;
            return EVAL_OK;
        }
        if (ref_is_scalar(declared, NOLL_TYPE_I64) || ref_is_scalar(declared, NOLL_TYPE_I32)){
            int64_t ivalue = 0;
            status = int_operand_value(stmt->as.let.initializer, env, value, &ivalue);
            if (status != EVAL_OK)
                return status;
            if (!environment_set_int(env, stmt->as.let.name, ivalue))
                return EVAL_OUT_OF_MEMORY;
            *result = (double)ivalue;
            return EVAL_OK;
        }
        if (ref_is_scalar(declared, NOLL_TYPE_BOOL)){
            int bvalue = value != 0.0;
            if (!environment_set_bool(env, stmt->as.let.name, bvalue))
                return EVAL_OUT_OF_MEMORY;
            *result = bvalue ? 1.0 : 0.0;
            return EVAL_OK;
        }
        if (declared.kind == NOLL_TYPE_REF_NOMINAL &&
            noll_types_nominal(declared.nominal_id) && noll_types_nominal(declared.nominal_id)->is_enum){
            NollType underlying = noll_types_nominal(declared.nominal_id)->underlying;
            double wrapped = trunc_to_width(value, (int)(noll_type_size(underlying) * 8), !noll_type_is_signed(underlying));
            if (!environment_set_int(env, stmt->as.let.name, (int64_t)wrapped))
                return EVAL_OUT_OF_MEMORY;
            *result = wrapped;
            return EVAL_OK;
        }
        if (ref_is_scalar(declared, NOLL_TYPE_CHAR)){
            int64_t cvalue = (int64_t)trunc_to_width(value, 8, 0);
            if (!environment_set_int(env, stmt->as.let.name, cvalue))
                return EVAL_OUT_OF_MEMORY;
            *result = (double)cvalue;
            return EVAL_OK;
        }
        if (declared.kind == NOLL_TYPE_REF_FUNC){
            if (!environment_set_int(env, stmt->as.let.name, (int64_t)value))
                return EVAL_OUT_OF_MEMORY;
            *result = value;
            return EVAL_OK;
        }
        if (!noll_type_ref_is_invalid(declared) && !ref_is_scalar(declared, NOLL_TYPE_F64))
            return EVAL_INVALID_EXPRESSION;
        if (!environment_set(env, stmt->as.let.name, value))
            return EVAL_OUT_OF_MEMORY;
        *result = value;
        return EVAL_OK;
    }
    case STMT_EXTERN:
        if (!environment_set_extern_function(env, stmt->as.function.name, stmt->as.function.parameters, stmt->as.function.parameter_types, stmt->as.function.parameter_count, stmt->as.function.return_type))
            return EVAL_OUT_OF_MEMORY;
        *result = 0.0;
        return EVAL_OK;
    case STMT_FUNCTION:
        if (!environment_set_function_typed(env, stmt->as.function.name, stmt->as.function.parameters, stmt->as.function.parameter_types, stmt->as.function.parameter_count, stmt->as.function.return_type, stmt->as.function.body))
            return EVAL_OUT_OF_MEMORY;
        *result = 0.0;
        return EVAL_OK;
    case STMT_BLOCK: {
        /* Child scope: let bindings stay in this scope and shadow outer names.
         * Direct function declarations are hoisted for the whole block:
         * they are registered, in order, before any statement executes. */
        Environment local;
        environment_init_scope(&local, env);
        double block_result = 0.0;
        double child_result = 0.0;
        EvalStatus status = EVAL_OK;
        for (size_t i = 0; i < stmt->as.block.statement_count; i++){
            const Stmt *child = stmt->as.block.statements[i];
            if (child && child->kind == STMT_FUNCTION){
                if (!environment_set_function_typed(&local, child->as.function.name, child->as.function.parameters, child->as.function.parameter_types, child->as.function.parameter_count, child->as.function.return_type, child->as.function.body)){
                    status = EVAL_OUT_OF_MEMORY;
                    break;
                }
            }
        }
        const Stmt **defers = NULL;
        size_t defer_count = 0;
        size_t defer_cap = 0;
        for (size_t i = 0; status == EVAL_OK && i < stmt->as.block.statement_count; i++){
            const Stmt *child = stmt->as.block.statements[i];
            if (child && child->kind == STMT_FUNCTION)
                continue;
            if (child && child->kind == STMT_DEFER){
                if (defer_count == defer_cap){
                    size_t next = defer_cap ? defer_cap * 2 : 4;
                    const Stmt **grown = realloc(defers, next * sizeof(*grown));
                    if (!grown){
                        status = EVAL_OUT_OF_MEMORY;
                        break;
                    }
                    defers = grown;
                    defer_cap = next;
                }
                defers[defer_count++] = child->as.defer_stmt.stmt;
                continue;
            }
            child_result = 0.0;
            status = eval_statement_node(child, &local, &child_result, depth + 1);
            if (status != EVAL_OK)
                break;
            if (child->kind == STMT_EXPRESSION || child->kind == STMT_BLOCK ||
                child->kind == STMT_IF || child->kind == STMT_ASSIGN || child->kind == STMT_WHILE)
                block_result = child_result;
        }
        for (size_t di = defer_count; di > 0; di--){
            double dummy = 0.0;
            EvalStatus ds = eval_statement_node(defers[di - 1], &local, &dummy, depth + 1);
            if (ds != EVAL_OK && status == EVAL_OK)
                status = ds;
        }
        free(defers);
        environment_free(&local);
        if (status == EVAL_RETURN){
            *result = child_result;
            return status;
        }
        if (status != EVAL_OK)
            return status;
        *result = block_result;
        return EVAL_OK;
    }
    case STMT_AGGREGATE:
        *result = 0.0;
        return EVAL_OK;
    case STMT_ASSIGN_FIELD: {
        size_t address = 0;
        Expr field_view;
        memset(&field_view, 0, sizeof(field_view));
        field_view.kind = EXPR_FIELD;
        field_view.as.field.base = stmt->as.assign_field.base;
        field_view.as.field.field = stmt->as.assign_field.field;
        EvalStatus status = eval_object_address(&field_view, env, &address, depth);
        if (status != EVAL_OK)
            return status;
        int nominal_id = -1;
        const Expr *base = stmt->as.assign_field.base;
        if (base->kind == EXPR_SYMBOL){
            int base_kind = 0;
            int ptr_kind = 0;
            size_t length = 0;
            size_t entry_address = 0;
            int elem_kind = 0;
            if (environment_entry_info(env, base->as.symbol.name, &base_kind, &ptr_kind, &length, &entry_address, &elem_kind) >= 0 && base_kind == 3){
                nominal_id = environment_entry_nominal(env, base->as.symbol.name);
            }
        }
        if (nominal_id < 0 && !expr_nominal_type(base, env, &nominal_id))
            return EVAL_INVALID_EXPRESSION;
        const NollField *field = noll_types_field(nominal_id, stmt->as.assign_field.field, strlen(stmt->as.assign_field.field));
        if (!field)
            return EVAL_INVALID_EXPRESSION;
        size_t field_address = address;
        if (field->type.kind == NOLL_TYPE_REF_NOMINAL && (!noll_types_nominal(field->type.nominal_id)->is_enum || noll_types_enum_tagged(field->type.nominal_id))){
            status = eval_struct_init_into(env, field_address, field->type.nominal_id, stmt->as.assign_field.value, depth);
            if (status != EVAL_OK)
                return status;
            *result = 0.0;
            return EVAL_OK;
        }
        if (field->type.kind == NOLL_TYPE_REF_ARRAY && stmt->as.assign_field.value->kind == EXPR_ARRAY_INIT){
            int elem_kind = ref_category_kind(field->type.elem_nominal >= 0
                ? noll_type_ref_nominal(field->type.elem_nominal)
                : noll_type_ref_scalar(field->type.scalar));
            for (size_t i = 0; i < stmt->as.assign_field.value->as.array_init.element_count; i++){
                double element = 0.0;
                status = eval_node(stmt->as.assign_field.value->as.array_init.elements[i], env, &element, depth);
                if (status != EVAL_OK)
                    return status;
                status = write_memory_value(env, field_address + i * 8, elem_kind, element);
                if (status != EVAL_OK)
                    return status;
            }
            *result = 0.0;
            return EVAL_OK;
        }
        double value = 0.0;
        status = eval_node(stmt->as.assign_field.value, env, &value, depth);
        if (status != EVAL_OK)
            return status;
        status = write_memory_value(env, field_address, ref_category_kind(field->type), value);
        if (status != EVAL_OK)
            return status;
        *result = value;
        return EVAL_OK;
    }
    case STMT_ASSIGN_DEREF: {
        int kind = 0;
        if (!expr_pointee_kind(stmt->as.assign_deref.pointer, env, &kind))
            return EVAL_INVALID_EXPRESSION;
        double pointer_value = 0.0;
        EvalStatus status = eval_node(stmt->as.assign_deref.pointer, env, &pointer_value, depth);
        if (status != EVAL_OK)
            return status;
        double value = 0.0;
        status = eval_node(stmt->as.assign_deref.value, env, &value, depth);
        if (status != EVAL_OK)
            return status;
        status = write_memory_value(env, (size_t)(int64_t)pointer_value, kind, value);
        if (status != EVAL_OK)
            return status;
        *result = value;
        return EVAL_OK;
    }
    case STMT_ASSIGN_INDEX: {
        /* Build a temporary index node view through the shared helper. */
        Expr index_view;
        memset(&index_view, 0, sizeof(index_view));
        index_view.kind = EXPR_INDEX;
        index_view.as.index.base = stmt->as.assign_index.base;
        index_view.as.index.index = stmt->as.assign_index.index;
        size_t address = 0;
        int kind = 0;
        EvalStatus status = eval_index_address(&index_view, env, &address, &kind, depth);
        if (status != EVAL_OK)
            return status;
        double value = 0.0;
        status = eval_node(stmt->as.assign_index.value, env, &value, depth);
        if (status != EVAL_OK)
            return status;
        status = write_memory_value(env, address, kind, value);
        if (status != EVAL_OK)
            return status;
        *result = value;
        return EVAL_OK;
    }
    case STMT_ASSIGN: {
        int entry_kind = 0;
        int ptr_kind = 0;
        size_t array_length = 0;
        size_t entry_address = 0;
        int elem_kind = 0;
        int found = environment_entry_info(env, stmt->as.assign.name, &entry_kind, &ptr_kind, &array_length, &entry_address, &elem_kind);
        if (found < 0)
            return EVAL_UNDEFINED_SYMBOL;
        if (environment_entry_nominal(env, stmt->as.assign.name) >= 0 && array_length){
            int nominal_id = environment_entry_nominal(env, stmt->as.assign.name);
            EvalStatus status = eval_struct_init_into(env, entry_address, nominal_id, stmt->as.assign.value, depth);
            if (status != EVAL_OK)
                return status;
            *result = 0.0;
            return EVAL_OK;
        }
        if (array_length){
            const Expr *init = stmt->as.assign.value;
            if (init->kind != EXPR_ARRAY_INIT || init->as.array_init.element_count != array_length)
                return EVAL_INVALID_EXPRESSION;
            for (size_t i = 0; i < array_length; i++){
                double element = 0.0;
                EvalStatus status = eval_node(init->as.array_init.elements[i], env, &element, depth);
                if (status != EVAL_OK)
                    return status;
                status = write_memory_value(env, entry_address + i * 8, elem_kind, element);
                if (status != EVAL_OK)
                    return status;
            }
            *result = 0.0;
            return EVAL_OK;
        }
        double value;
        EvalStatus status = eval_node(stmt->as.assign.value, env, &value, depth);
        if (status == EVAL_RETURN){
            *result = value;
            return status;
        }
        if (status != EVAL_OK)
            return status;
        if (entry_kind == 3){
            if (!environment_assign_ptr(env, stmt->as.assign.name, (size_t)(int64_t)value))
                return EVAL_UNDEFINED_SYMBOL;
            *result = value;
            return EVAL_OK;
        }
        if (environment_is_bool_var(env, stmt->as.assign.name) == 1){
            int bvalue = value != 0.0;
            if (!environment_assign_bool(env, stmt->as.assign.name, bvalue))
                return EVAL_UNDEFINED_SYMBOL;
            *result = bvalue ? 1.0 : 0.0;
            return EVAL_OK;
        }
        if (environment_is_int_var(env, stmt->as.assign.name) == 1){
            int64_t ivalue = (int64_t)value;
            if (!environment_assign_int(env, stmt->as.assign.name, ivalue))
                return EVAL_UNDEFINED_SYMBOL;
            *result = (double)ivalue;
            return EVAL_OK;
        }
        if (!environment_assign(env, stmt->as.assign.name, value))
            return EVAL_UNDEFINED_SYMBOL;
        *result = value;
        return EVAL_OK;
    }
    case STMT_IF: {
        double condition = 0.0;
        EvalStatus status = eval_node(stmt->as.if_statement.condition, env, &condition, depth);
        if (status == EVAL_RETURN){
            *result = condition;
            return status;
        }
        if (status != EVAL_OK)
            return status;
        if (condition != 0.0)
            return eval_statement_node(stmt->as.if_statement.then_branch, env, result, depth + 1);
        if (stmt->as.if_statement.else_branch)
            return eval_statement_node(stmt->as.if_statement.else_branch, env, result, depth + 1);
        *result = 0.0;
        return EVAL_OK;
    }
    case STMT_RETURN: {
        if (!stmt->as.return_statement.value){
            *result = 0.0;
            return EVAL_RETURN;
        }
        EvalStatus status = eval_node(stmt->as.return_statement.value, env, result, depth);
        if (status != EVAL_OK)
            return status;
        return EVAL_RETURN;
    }
    case STMT_WHILE: {
        double last = 0.0;
        for (;;){
            double condition = 0.0;
            EvalStatus status = eval_node(stmt->as.while_statement.condition, env, &condition, depth);
            if (status == EVAL_RETURN){
                *result = condition;
                return status;
            }
            if (status != EVAL_OK)
                return status;
            if (condition == 0.0)
                break;
            if (++loop_iterations > MAX_LOOP_ITERATIONS)
                return EVAL_LOOP_LIMIT;
            status = eval_statement_node(stmt->as.while_statement.body, env, &last, depth + 1);
            if (status == EVAL_BREAK)
                break;
            if (status == EVAL_CONTINUE)
                continue;
            if (status == EVAL_RETURN){
                *result = last;
                return status;
            }
            if (status != EVAL_OK)
                return status;
        }
        *result = last;
        return EVAL_OK;
    }
    case STMT_BREAK:
        *result = 0.0;
        return EVAL_BREAK;
    case STMT_CONTINUE:
        *result = 0.0;
        return EVAL_CONTINUE;
    case STMT_DEFER:
        *result = 0.0;
        return EVAL_OK;
    case STMT_FOR: {
        Environment local;
        environment_init_scope(&local, env);
        double last = 0.0;
        EvalStatus status = EVAL_OK;
        if (stmt->as.for_statement.init){
            status = eval_statement_node(stmt->as.for_statement.init, &local, &last, depth + 1);
            if (status != EVAL_OK && status != EVAL_BREAK && status != EVAL_CONTINUE){
                environment_free(&local);
                return status;
            }
            if (status == EVAL_BREAK || status == EVAL_CONTINUE)
                status = EVAL_OK;
        }
        for (;;){
            if (stmt->as.for_statement.condition){
                double condition = 0.0;
                status = eval_node(stmt->as.for_statement.condition, &local, &condition, depth + 1);
                if (status == EVAL_RETURN){
                    environment_free(&local);
                    *result = condition;
                    return status;
                }
                if (status != EVAL_OK){
                    environment_free(&local);
                    return status;
                }
                if (condition == 0.0)
                    break;
            }
            if (++loop_iterations > MAX_LOOP_ITERATIONS){
                environment_free(&local);
                return EVAL_LOOP_LIMIT;
            }
            status = eval_statement_node(stmt->as.for_statement.body, &local, &last, depth + 1);
            if (status == EVAL_BREAK){
                status = EVAL_OK;
                break;
            }
            if (status != EVAL_OK && status != EVAL_CONTINUE){
                environment_free(&local);
                return status;
            }
            if (stmt->as.for_statement.step){
                status = eval_statement_node(stmt->as.for_statement.step, &local, &last, depth + 1);
                if (status == EVAL_BREAK){
                    status = EVAL_OK;
                    break;
                }
                if (status != EVAL_OK && status != EVAL_CONTINUE){
                    environment_free(&local);
                    return status;
                }
            }
        }
        environment_free(&local);
        *result = last;
        return EVAL_OK;
    }
    }
    return EVAL_INVALID_EXPRESSION;
}
