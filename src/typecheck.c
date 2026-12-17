/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdlib.h>
#include <string.h>
#include "typecheck.h"
#include "eval.h"
typedef struct {
    char *name;
    NollTypeRef type;
    int depth;
    int is_private;
    int module_id;
} VarBinding;
typedef struct VarScope {
    VarBinding *bindings;
    size_t count;
    size_t capacity;
    struct VarScope *parent;
} VarScope;
typedef struct {
    char *name;
    NollTypeRef *parameter_types;
    size_t parameter_count;
    NollTypeRef return_type;
    int is_extern;
    int is_top_level;
    int is_private;
    int module_id;
} FuncBinding;
typedef struct FuncScope {
    FuncBinding *bindings;
    size_t count;
    size_t capacity;
    struct FuncScope *parent;
} FuncScope;
typedef struct {
    VarScope *vars;
    FuncScope *funcs;
    NollTypeRef current_return;
    const char *current_function;
    int in_function;
    int typed;
    int function_depth;
    int loop_depth;
    int defer_depth;
    int current_module_id;
    TypeDiagnostic *diag;
} Checker;
static void diag_expr(Checker *checker, TypecheckStatus status, const Expr *expr, NollTypeRef expected, NollTypeRef actual){
    if (!checker->diag || checker->diag->status != TYPECHECK_OK)
        return;
    checker->diag->status = status;
    checker->diag->expression = expr;
    checker->diag->statement = NULL;
    checker->diag->function_name = checker->current_function;
    checker->diag->expected = expected;
    checker->diag->actual = actual;
    checker->diag->line = expr ? expr->line : 0;
    checker->diag->column = expr ? expr->column : 0;
}
static void diag_stmt(Checker *checker, TypecheckStatus status, const Stmt *stmt, NollTypeRef expected, NollTypeRef actual){
    if (!checker->diag || checker->diag->status != TYPECHECK_OK)
        return;
    checker->diag->status = status;
    checker->diag->statement = stmt;
    checker->diag->expression = NULL;
    checker->diag->function_name = checker->current_function;
    checker->diag->expected = expected;
    checker->diag->actual = actual;
    checker->diag->line = stmt ? stmt->line : 0;
    checker->diag->column = stmt ? stmt->column : 0;
}
static NollTypeRef scalar_ref(NollType type){
    return noll_type_ref_scalar(type);
}
static NollTypeRef invalid_ref(void){
    return noll_type_ref_scalar(NOLL_TYPE_INVALID);
}
static int ref_is(NollTypeRef ref, NollType type){
    return ref.kind == NOLL_TYPE_REF_SCALAR && ref.scalar == type;
}
static char *copy_string(const char *text){
    size_t length = strlen(text);
    char *copy = malloc(length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, text, length + 1);
    return copy;
}
static void var_scope_free_chain(VarScope *scope){
    while (scope){
        VarScope *parent = scope->parent;
        for (size_t i = 0; i < scope->count; i++)
            free(scope->bindings[i].name);
        free(scope->bindings);
        free(scope);
        scope = parent;
    }
}
static void func_scope_free_chain(FuncScope *scope){
    while (scope){
        FuncScope *parent = scope->parent;
        for (size_t i = 0; i < scope->count; i++){
            free(scope->bindings[i].name);
            free(scope->bindings[i].parameter_types);
        }
        free(scope->bindings);
        free(scope);
        scope = parent;
    }
}
static int var_scope_enter(Checker *checker){
    VarScope *scope = calloc(1, sizeof(*scope));
    if (!scope)
        return 0;
    scope->parent = checker->vars;
    checker->vars = scope;
    return 1;
}
static int func_scope_enter(Checker *checker){
    FuncScope *scope = calloc(1, sizeof(*scope));
    if (!scope)
        return 0;
    scope->parent = checker->funcs;
    checker->funcs = scope;
    return 1;
}
static void var_scope_exit(Checker *checker){
    VarScope *scope = checker->vars;
    if (!scope)
        return;
    checker->vars = scope->parent;
    scope->parent = NULL;
    var_scope_free_chain(scope);
}
static void func_scope_exit(Checker *checker){
    FuncScope *scope = checker->funcs;
    if (!scope)
        return;
    checker->funcs = scope->parent;
    scope->parent = NULL;
    func_scope_free_chain(scope);
}
static int var_declare(Checker *checker, const char *name, NollTypeRef type){
    VarScope *scope = checker->vars;
    if (!scope)
        return 0;
    for (size_t i = 0; i < scope->count; i++){
        if (strcmp(scope->bindings[i].name, name) == 0){
            scope->bindings[i].type = type;
            scope->bindings[i].depth = checker->function_depth;
            return 1;
        }
    }
    if (scope->count == scope->capacity){
        size_t next = scope->capacity ? scope->capacity * 2 : 8;
        VarBinding *items = realloc(scope->bindings, next * sizeof(*items));
        if (!items)
            return 0;
        scope->bindings = items;
        scope->capacity = next;
    }
    char *copy = copy_string(name);
    if (!copy)
        return 0;
    scope->bindings[scope->count].name = copy;
    scope->bindings[scope->count].type = type;
    scope->bindings[scope->count].depth = checker->function_depth;
    scope->bindings[scope->count].is_private = 0;
    scope->bindings[scope->count].module_id = checker->current_module_id;
    scope->count++;
    return 1;
}
static void var_set_visibility(Checker *checker, const char *name, int is_private, int module_id){
    VarScope *scope = checker->vars;
    if (!scope || !name)
        return;
    for (size_t i = 0; i < scope->count; i++){
        if (strcmp(scope->bindings[i].name, name) == 0){
            scope->bindings[i].is_private = is_private ? 1 : 0;
            scope->bindings[i].module_id = module_id;
            return;
        }
    }
}
static const VarBinding *var_lookup_binding(const Checker *checker, const char *name){
    for (const VarScope *scope = checker->vars; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->bindings[i].name, name) == 0)
                return &scope->bindings[i];
        }
    }
    return NULL;
}
static int var_lookup(const Checker *checker, const char *name, NollTypeRef *out){
    const VarBinding *binding = var_lookup_binding(checker, name);
    if (!binding)
        return 0;
    *out = binding->type;
    return 1;
}
static const FuncBinding *func_lookup(const Checker *checker, const char *name){
    for (const FuncScope *scope = checker->funcs; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->bindings[i].name, name) == 0)
                return &scope->bindings[i];
        }
    }
    return NULL;
}
static NollTypeRef parameter_type_of(const Stmt *function_stmt, size_t index){
    if (function_stmt->as.function.parameter_types &&
        !noll_type_ref_is_invalid(function_stmt->as.function.parameter_types[index]))
        return function_stmt->as.function.parameter_types[index];
    return scalar_ref(NOLL_TYPE_F64);
}
static int func_declare(Checker *checker, const Stmt *function_stmt){
    FuncScope *scope = checker->funcs;
    if (!scope || !function_stmt->as.function.name)
        return 0;
    const char *name = function_stmt->as.function.name;
    size_t count = function_stmt->as.function.parameter_count;
    for (size_t i = 0; i < scope->count; i++){
        if (strcmp(scope->bindings[i].name, name) == 0){
            free(scope->bindings[i].parameter_types);
            scope->bindings[i].parameter_types = NULL;
            scope->bindings[i].parameter_count = count;
        }
    }
    size_t slot = 0;
    int found = 0;
    for (size_t i = 0; i < scope->count; i++){
        if (strcmp(scope->bindings[i].name, name) == 0){
            slot = i;
            found = 1;
            break;
        }
    }
    if (!found){
        if (scope->count == scope->capacity){
            size_t next = scope->capacity ? scope->capacity * 2 : 8;
            FuncBinding *items = realloc(scope->bindings, next * sizeof(*items));
            if (!items)
                return 0;
            scope->bindings = items;
            scope->capacity = next;
        }
        slot = scope->count++;
        scope->bindings[slot].name = copy_string(name);
        if (!scope->bindings[slot].name)
            return 0;
        scope->bindings[slot].parameter_types = NULL;
        scope->bindings[slot].parameter_count = count;
        scope->bindings[slot].is_extern = 0;
        scope->bindings[slot].is_top_level = 0;
    }
    NollTypeRef *types = NULL;
    if (count){
        types = malloc(count * sizeof(*types));
        if (!types)
            return 0;
        for (size_t i = 0; i < count; i++)
            types[i] = parameter_type_of(function_stmt, i);
    }
    free(scope->bindings[slot].parameter_types);
    scope->bindings[slot].parameter_types = types;
    scope->bindings[slot].parameter_count = count;
    scope->bindings[slot].return_type = !noll_type_ref_is_invalid(function_stmt->as.function.return_type)
        ? function_stmt->as.function.return_type : scalar_ref(NOLL_TYPE_F64);
    scope->bindings[slot].is_extern = function_stmt->kind == STMT_EXTERN;
    scope->bindings[slot].is_top_level = checker->function_depth == 0;
    scope->bindings[slot].is_private = function_stmt->is_private ? 1 : 0;
    scope->bindings[slot].module_id = function_stmt->module_id;
    return 1;
}
static int compatible(const Checker *checker, NollTypeRef expected, NollTypeRef actual, int actual_is_literal){
    if (noll_type_ref_is_invalid(expected))
        return actual.kind == NOLL_TYPE_REF_SCALAR &&
               (actual.scalar == NOLL_TYPE_F64 || actual.scalar == NOLL_TYPE_I64 || actual.scalar == NOLL_TYPE_BOOL);
    if (actual.kind == NOLL_TYPE_REF_NULL)
        return expected.kind == NOLL_TYPE_REF_POINTER || expected.kind == NOLL_TYPE_REF_FUNC;
    if (expected.kind == NOLL_TYPE_REF_NULL)
        return 0;
    if (expected.kind == NOLL_TYPE_REF_NOMINAL){
        return actual.kind == NOLL_TYPE_REF_NOMINAL && actual.nominal_id == expected.nominal_id;
    }
    if (expected.kind == NOLL_TYPE_REF_POINTER){
        if (actual.kind == NOLL_TYPE_REF_NULL)
            return 1;
        /* *u8 is the raw-memory pointer type: freely convertible
         * with every other pointer type (the noll spelling of a
         * C void* round-trip). */
        if (actual.kind == NOLL_TYPE_REF_POINTER &&
            ((expected.pointee_nominal < 0 && expected.scalar == NOLL_TYPE_U8) ||
             (actual.pointee_nominal < 0 && actual.scalar == NOLL_TYPE_U8)))
            return 1;
        if (actual.kind != NOLL_TYPE_REF_POINTER)
            return 0;
        if (expected.pointee_nominal >= 0 || actual.pointee_nominal >= 0){
            if (expected.pointee_nominal != actual.pointee_nominal)
                return 0;
        } else if (actual.scalar != expected.scalar)
            return 0;
        /* Mutable may flow into const, never the reverse. */
        return expected.pointee_const || !actual.pointee_const;
    }
    if (expected.kind == NOLL_TYPE_REF_ARRAY)
        return noll_type_ref_equal(expected, actual);
    if (expected.kind == NOLL_TYPE_REF_FUNC || actual.kind == NOLL_TYPE_REF_FUNC){
        if (expected.kind != NOLL_TYPE_REF_FUNC || actual.kind != NOLL_TYPE_REF_FUNC)
            return 0;
        if (noll_type_ref_equal(expected, actual))
            return 1;
        /* A convention mismatch is allowed only when the scalar
         * conventions coincide: no aggregate parameters or return
         * (those are passed differently internal vs extern). */
        const NollFuncSig *esig = noll_types_func_signature(expected.nominal_id);
        const NollFuncSig *asig = noll_types_func_signature(actual.nominal_id);
        if (!esig || !asig || esig->parameter_count != asig->parameter_count)
            return 0;
        if (!noll_type_ref_equal(esig->return_type, asig->return_type))
            return 0;
        for (size_t i = 0; i < esig->parameter_count; i++){
            if (!noll_type_ref_equal(esig->parameters[i], asig->parameters[i]))
                return 0;
        }
        NollTypeRef all[2];
        all[0] = esig->return_type;
        (void)all;
        NollTypeRef agg_check[65];
        size_t n = 0;
        agg_check[n++] = esig->return_type;
        for (size_t i = 0; i < esig->parameter_count && n < 65; i++)
            agg_check[n++] = esig->parameters[i];
        for (size_t i = 0; i < n; i++){
            NollTypeRef t = agg_check[i];
            if (t.kind == NOLL_TYPE_REF_ARRAY)
                return 0;
            if (t.kind == NOLL_TYPE_REF_NOMINAL){
                const NollNominal *entry = noll_types_nominal(t.nominal_id);
                if (!entry || !entry->is_enum)
                    return 0;
            }
        }
        return 1;
    }
    if (actual.kind != NOLL_TYPE_REF_SCALAR)
        return 0;
    if (expected.scalar == actual.scalar)
        return 1;
    if (noll_type_is_integer(expected.scalar) && actual.scalar == NOLL_TYPE_I64 && actual_is_literal)
        return 1;
    if (expected.scalar == NOLL_TYPE_F64 && actual.scalar == NOLL_TYPE_I64 && actual_is_literal)
        return 1;
    if (expected.scalar == NOLL_TYPE_I32 && actual.scalar == NOLL_TYPE_I64 && actual_is_literal)
        return 1;
    if (expected.scalar == NOLL_TYPE_I64 && actual.scalar == NOLL_TYPE_I32)
        return 1;
    if (noll_type_is_integer(expected.scalar) && noll_type_is_integer(actual.scalar) &&
        noll_type_is_signed(expected.scalar) == noll_type_is_signed(actual.scalar) &&
        noll_type_size(expected.scalar) > noll_type_size(actual.scalar))
        return 1;
    if (expected.scalar == NOLL_TYPE_I64 && actual.scalar == NOLL_TYPE_I64 && actual_is_literal)
        return 1;
    if (!checker->typed && expected.scalar == NOLL_TYPE_F64 && actual.scalar == NOLL_TYPE_BOOL)
        return 1;
    return 0;
}
static int scalar_compatible(const Checker *checker, NollType expected, NollTypeRef actual, int actual_is_literal){
    return compatible(checker, scalar_ref(expected), actual, actual_is_literal);
}
static int annotation_supported(NollTypeRef type, unsigned depth){
    if (depth > 32)
        return 0;
    if (noll_type_ref_is_invalid(type))
        return 1;
    if (type.kind == NOLL_TYPE_REF_SCALAR)
        return type.scalar == NOLL_TYPE_VOID || noll_type_lowering_supported(type.scalar);
    if (type.kind == NOLL_TYPE_REF_FUNC){
        const NollFuncSig *sig = noll_types_func_signature(type.nominal_id);
        if (!sig)
            return 0;
        for (size_t i = 0; i < sig->parameter_count; i++){
            if (!annotation_supported(sig->parameters[i], depth + 1))
                return 0;
        }
        return annotation_supported(sig->return_type, depth + 1);
    }
    if (type.kind == NOLL_TYPE_REF_POINTER){
        if (type.pointee_nominal >= 0){
            const NollNominal *entry = noll_types_nominal(type.pointee_nominal);
            return entry && entry->defined;
        }
        return noll_type_lowering_supported(type.scalar);
    }
    if (type.kind == NOLL_TYPE_REF_ARRAY){
        if (type.elem_nominal >= 0){
            const NollNominal *entry = noll_types_nominal(type.elem_nominal);
            return type.array_length > 0 && entry && entry->defined && noll_types_layout(type.elem_nominal);
        }
        return type.array_length > 0 && noll_type_lowering_supported(type.scalar);
    }
    if (type.kind == NOLL_TYPE_REF_NOMINAL){
        const NollNominal *entry = noll_types_nominal(type.nominal_id);
        return entry && entry->defined && noll_types_layout(type.nominal_id);
    }
    return 0;
}
static int nominal_is_accessible(const Checker *checker, int nominal_id){
    if (nominal_id < 0)
        return 1;
    const NollNominal *entry = noll_types_nominal(nominal_id);
    if (!entry || !entry->is_private)
        return 1;
    return entry->module_id == checker->current_module_id;
}
static TypecheckStatus check_annotation(Checker *checker, const Stmt *stmt, NollTypeRef type){
    int supported = annotation_supported(type, 0);
    if (!supported){
        diag_stmt(checker, TYPECHECK_UNSUPPORTED_TYPE, stmt, invalid_ref(), type.kind == NOLL_TYPE_REF_SCALAR ? type : scalar_ref(type.scalar));
        return TYPECHECK_UNSUPPORTED_TYPE;
    }
    int nid = -1;
    if (type.kind == NOLL_TYPE_REF_NOMINAL)
        nid = type.nominal_id;
    else if (type.kind == NOLL_TYPE_REF_POINTER)
        nid = type.pointee_nominal;
    else if (type.kind == NOLL_TYPE_REF_ARRAY)
        nid = type.elem_nominal;
    if (nid >= 0 && !nominal_is_accessible(checker, nid)){
        diag_stmt(checker, TYPECHECK_PRIVATE_ACCESS, stmt, invalid_ref(), noll_type_ref_nominal(nid));
        return TYPECHECK_PRIVATE_ACCESS;
    }
    return TYPECHECK_OK;
}
static TypecheckStatus check_expr(Checker *checker, const Expr *expr, NollTypeRef *out_type, int *out_literal);
static TypecheckStatus check_array_init_elements(Checker *checker, const Expr *init, NollTypeRef array_type);
static TypecheckStatus check_stmt(Checker *checker, const Stmt *stmt);
static int is_float_literal(const char *lexeme){
    return lexeme && (strchr(lexeme, '.') || strchr(lexeme, 'e') || strchr(lexeme, 'E'));
}
static TypecheckStatus check_call(Checker *checker, const Expr *expr, NollTypeRef *out_type, int *out_literal){
    *out_literal = 0;
    const char *name = expr->as.call.name;
    size_t count = expr->as.call.argument_count;
    {
        int nominal_id = noll_types_find(name, strlen(name));
        const NollNominal *entry = nominal_id >= 0 ? noll_types_nominal(nominal_id) : NULL;
        if (entry && entry->is_enum && !func_lookup(checker, name)){
            if (count != 1){
                diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, invalid_ref(), invalid_ref());
                return TYPECHECK_WRONG_ARGUMENT_COUNT;
            }
            NollTypeRef arg = invalid_ref();
            int literal = 0;
            TypecheckStatus status = check_expr(checker, expr->as.call.arguments[0], &arg, &literal);
            if (status != TYPECHECK_OK)
                return status;
            if (!scalar_compatible(checker, entry->underlying, arg, literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(entry->underlying), arg);
                return TYPECHECK_TYPE_MISMATCH;
            }
            *out_type = noll_type_ref_nominal(nominal_id);
            return TYPECHECK_OK;
        }
    }
    {
        const VarBinding *var_binding = var_lookup_binding(checker, name);
        if (var_binding && var_binding->type.kind == NOLL_TYPE_REF_FUNC){
            const NollFuncSig *sig = noll_types_func_signature(var_binding->type.nominal_id);
            if (!sig){
                diag_expr(checker, TYPECHECK_UNSUPPORTED_TYPE, expr, invalid_ref(), var_binding->type);
                return TYPECHECK_UNSUPPORTED_TYPE;
            }
            if (count != sig->parameter_count){
                diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, invalid_ref(), invalid_ref());
                return TYPECHECK_WRONG_ARGUMENT_COUNT;
            }
            for (size_t i = 0; i < count; i++){
                NollTypeRef arg = invalid_ref();
                int literal = 0;
                if (sig->parameters[i].kind == NOLL_TYPE_REF_ARRAY &&
                    expr->as.call.arguments[i]->kind == EXPR_ARRAY_INIT){
                    TypecheckStatus astatus = check_array_init_elements(checker, expr->as.call.arguments[i], sig->parameters[i]);
                    if (astatus != TYPECHECK_OK)
                        return astatus;
                    continue;
                }
                TypecheckStatus astatus = check_expr(checker, expr->as.call.arguments[i], &arg, &literal);
                if (astatus != TYPECHECK_OK)
                    return astatus;
                if (!compatible(checker, sig->parameters[i], arg, literal)){
                    diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, sig->parameters[i], arg);
                    return TYPECHECK_TYPE_MISMATCH;
                }
            }
            *out_type = sig->return_type;
            return TYPECHECK_OK;
        }
        if (var_binding && var_binding->depth >= 0 && !func_lookup(checker, name) && checker->typed){
            /* A typed local shadows any function of this name, and
             * it is not callable. */
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, invalid_ref(), var_binding->type);
            return TYPECHECK_TYPE_MISMATCH;
        }
    }
    if (eval_is_builtin_function(name)){
        {
            static const struct { const char *name; NollType type; } conversions[] = {
                {"to_i8", NOLL_TYPE_I8}, {"to_i16", NOLL_TYPE_I16},
                {"to_u8", NOLL_TYPE_U8}, {"to_u16", NOLL_TYPE_U16},
                {"to_u32", NOLL_TYPE_U32}, {"to_u64", NOLL_TYPE_U64}, {"to_char", NOLL_TYPE_CHAR}
            };
            for (size_t ci = 0; ci < sizeof(conversions) / sizeof(conversions[0]); ci++){
                if (strcmp(name, conversions[ci].name) == 0){
                    if (count != 1){
                        diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, scalar_ref(conversions[ci].type), invalid_ref());
                        return TYPECHECK_WRONG_ARGUMENT_COUNT;
                    }
                    NollTypeRef arg = invalid_ref();
                    int literal = 0;
                    TypecheckStatus status = check_expr(checker, expr->as.call.arguments[0], &arg, &literal);
                    if (status != TYPECHECK_OK)
                        return status;
                    if (arg.kind != NOLL_TYPE_REF_SCALAR && !(arg.kind == NOLL_TYPE_REF_NOMINAL && noll_types_nominal(arg.nominal_id) && noll_types_nominal(arg.nominal_id)->is_enum && !noll_types_enum_tagged(arg.nominal_id))){
                        diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(conversions[ci].type), arg);
                        return TYPECHECK_TYPE_MISMATCH;
                    }
                    *out_type = scalar_ref(conversions[ci].type);
                    return TYPECHECK_OK;
                }
            }
        }
        if (strcmp(name, "to_i64") == 0){
            if (count != 1){
                diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, scalar_ref(NOLL_TYPE_I64), scalar_ref(NOLL_TYPE_INVALID));
                return TYPECHECK_WRONG_ARGUMENT_COUNT;
            }
            NollTypeRef arg = invalid_ref();
            int literal = 0;
            TypecheckStatus status = check_expr(checker, expr->as.call.arguments[0], &arg, &literal);
            if (status != TYPECHECK_OK)
                return status;
            if (arg.kind != NOLL_TYPE_REF_SCALAR && !(arg.kind == NOLL_TYPE_REF_NOMINAL && noll_types_nominal(arg.nominal_id) && noll_types_nominal(arg.nominal_id)->is_enum && !noll_types_enum_tagged(arg.nominal_id))){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_I64), arg);
                return TYPECHECK_TYPE_MISMATCH;
            }
            *out_type = scalar_ref(NOLL_TYPE_I64);
            return TYPECHECK_OK;
        }
        if (strcmp(name, "to_i32") == 0){
            if (count != 1){
                diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, scalar_ref(NOLL_TYPE_I32), scalar_ref(NOLL_TYPE_INVALID));
                return TYPECHECK_WRONG_ARGUMENT_COUNT;
            }
            NollTypeRef arg = invalid_ref();
            int literal = 0;
            TypecheckStatus status = check_expr(checker, expr->as.call.arguments[0], &arg, &literal);
            if (status != TYPECHECK_OK)
                return status;
            if (arg.kind != NOLL_TYPE_REF_SCALAR && !(arg.kind == NOLL_TYPE_REF_NOMINAL && noll_types_nominal(arg.nominal_id) && noll_types_nominal(arg.nominal_id)->is_enum && !noll_types_enum_tagged(arg.nominal_id))){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_I32), arg);
                return TYPECHECK_TYPE_MISMATCH;
            }
            *out_type = scalar_ref(NOLL_TYPE_I32);
            return TYPECHECK_OK;
        }
        if (strcmp(name, "to_f64") == 0){
            if (count != 1){
                diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, scalar_ref(NOLL_TYPE_F64), scalar_ref(NOLL_TYPE_INVALID));
                return TYPECHECK_WRONG_ARGUMENT_COUNT;
            }
            NollTypeRef arg = invalid_ref();
            int literal = 0;
            TypecheckStatus status = check_expr(checker, expr->as.call.arguments[0], &arg, &literal);
            if (status != TYPECHECK_OK)
                return status;
            if (arg.kind != NOLL_TYPE_REF_SCALAR && !(arg.kind == NOLL_TYPE_REF_NOMINAL && noll_types_nominal(arg.nominal_id) && noll_types_nominal(arg.nominal_id)->is_enum && !noll_types_enum_tagged(arg.nominal_id))){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_F64), arg);
                return TYPECHECK_TYPE_MISMATCH;
            }
            *out_type = scalar_ref(NOLL_TYPE_F64);
            return TYPECHECK_OK;
        }
        if (strcmp(name, "ptr_add") == 0){
            if (count != 2){
                diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, scalar_ref(NOLL_TYPE_I64), scalar_ref(NOLL_TYPE_INVALID));
                return TYPECHECK_WRONG_ARGUMENT_COUNT;
            }
            NollTypeRef base = invalid_ref();
            int base_literal = 0;
            TypecheckStatus status = check_expr(checker, expr->as.call.arguments[0], &base, &base_literal);
            if (status != TYPECHECK_OK)
                return status;
            if (base.kind != NOLL_TYPE_REF_POINTER && base.kind != NOLL_TYPE_REF_NULL){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, noll_type_ref_pointer(NOLL_TYPE_U8, 0), base);
                return TYPECHECK_TYPE_MISMATCH;
            }
            NollTypeRef offset = invalid_ref();
            int offset_literal = 0;
            status = check_expr(checker, expr->as.call.arguments[1], &offset, &offset_literal);
            if (status != TYPECHECK_OK)
                return status;
            if (!scalar_compatible(checker, NOLL_TYPE_I64, offset, offset_literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_I64), offset);
                return TYPECHECK_TYPE_MISMATCH;
            }
            *out_type = base.kind == NOLL_TYPE_REF_NULL ? noll_type_ref_pointer(NOLL_TYPE_U8, 0) : base;
            return TYPECHECK_OK;
        }
        if (strcmp(name, "alloc") == 0){
            if (count != 1){
                diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, scalar_ref(NOLL_TYPE_I64), scalar_ref(NOLL_TYPE_INVALID));
                return TYPECHECK_WRONG_ARGUMENT_COUNT;
            }
            NollTypeRef arg = invalid_ref();
            int literal = 0;
            TypecheckStatus status = check_expr(checker, expr->as.call.arguments[0], &arg, &literal);
            if (status != TYPECHECK_OK)
                return status;
            if (!scalar_compatible(checker, NOLL_TYPE_I64, arg, literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_I64), arg);
                return TYPECHECK_TYPE_MISMATCH;
            }
            *out_type = noll_type_ref_pointer(NOLL_TYPE_U8, 0);
            return TYPECHECK_OK;
        }
        if (strcmp(name, "free") == 0){
            if (count != 1){
                diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, scalar_ref(NOLL_TYPE_VOID), scalar_ref(NOLL_TYPE_INVALID));
                return TYPECHECK_WRONG_ARGUMENT_COUNT;
            }
            NollTypeRef arg = invalid_ref();
            int literal = 0;
            TypecheckStatus status = check_expr(checker, expr->as.call.arguments[0], &arg, &literal);
            if (status != TYPECHECK_OK)
                return status;
            if (arg.kind != NOLL_TYPE_REF_POINTER && arg.kind != NOLL_TYPE_REF_NULL){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, noll_type_ref_pointer(NOLL_TYPE_U8, 0), arg);
                return TYPECHECK_TYPE_MISMATCH;
            }
            *out_type = scalar_ref(NOLL_TYPE_VOID);
            return TYPECHECK_OK;
        }
        if (strcmp(name, "panic") == 0){
            if (count != 1){
                diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, scalar_ref(NOLL_TYPE_BOOL), scalar_ref(NOLL_TYPE_INVALID));
                return TYPECHECK_WRONG_ARGUMENT_COUNT;
            }
            NollTypeRef arg = invalid_ref();
            int literal = 0;
            TypecheckStatus status = check_expr(checker, expr->as.call.arguments[0], &arg, &literal);
            if (status != TYPECHECK_OK)
                return status;
            if (arg.kind != NOLL_TYPE_REF_SCALAR){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_BOOL), arg);
                return TYPECHECK_TYPE_MISMATCH;
            }
            *out_type = scalar_ref(NOLL_TYPE_BOOL);
            return TYPECHECK_OK;
        }
        size_t expected = strcmp(name, "input") == 0 ? 0 :
                          strcmp(name, "pow") == 0 ? 2 : 1;
        if (count != expected){
            diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, scalar_ref(NOLL_TYPE_F64), scalar_ref(NOLL_TYPE_INVALID));
            return TYPECHECK_WRONG_ARGUMENT_COUNT;
        }
        for (size_t i = 0; i < count; i++){
            NollTypeRef arg = invalid_ref();
            int literal = 0;
            TypecheckStatus status = check_expr(checker, expr->as.call.arguments[i], &arg, &literal);
            if (status != TYPECHECK_OK)
                return status;
            if (!scalar_compatible(checker, NOLL_TYPE_F64, arg, literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_F64), arg);
                return TYPECHECK_TYPE_MISMATCH;
            }
        }
        *out_type = scalar_ref(NOLL_TYPE_F64);
        return TYPECHECK_OK;
    }
    const FuncBinding *target = func_lookup(checker, name);
    if (!target){
        diag_expr(checker, TYPECHECK_UNDEFINED_FUNCTION, expr, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
        return TYPECHECK_UNDEFINED_FUNCTION;
    }
    if (target->is_private && target->module_id != checker->current_module_id){
        diag_expr(checker, TYPECHECK_PRIVATE_ACCESS, expr, invalid_ref(), invalid_ref());
        return TYPECHECK_PRIVATE_ACCESS;
    }
    if (count != target->parameter_count){
        diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
        return TYPECHECK_WRONG_ARGUMENT_COUNT;
    }
    /* Copy the signature first: checking an argument cannot mutate
     * the binding, but keep the values in locals for clarity. */
    NollTypeRef return_type = target->return_type;
    for (size_t i = 0; i < count; i++){
        NollTypeRef arg = invalid_ref();
        int literal = 0;
        if (target->parameter_types && target->parameter_types[i].kind == NOLL_TYPE_REF_ARRAY &&
            expr->as.call.arguments[i]->kind == EXPR_ARRAY_INIT){
            TypecheckStatus status = check_array_init_elements(checker, expr->as.call.arguments[i], target->parameter_types[i]);
            if (status != TYPECHECK_OK)
                return status;
            continue;
        }
        TypecheckStatus status = check_expr(checker, expr->as.call.arguments[i], &arg, &literal);
        if (status != TYPECHECK_OK)
            return status;
        if (!compatible(checker, target->parameter_types[i], arg, literal)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, target->parameter_types[i], arg);
            return TYPECHECK_TYPE_MISMATCH;
        }
    }
    *out_type = return_type;
    return TYPECHECK_OK;
}
static TypecheckStatus check_binary(Checker *checker, const Expr *expr, NollTypeRef *out_type, int *out_literal){
    *out_literal = 0;
    NollTypeRef left_ref = invalid_ref();
    NollTypeRef right_ref = invalid_ref();
    int left_literal = 0;
    int right_literal = 0;
    TypecheckStatus status = check_expr(checker, expr->as.binary.left, &left_ref, &left_literal);
    if (status != TYPECHECK_OK)
        return status;
    status = check_expr(checker, expr->as.binary.right, &right_ref, &right_literal);
    if (status != TYPECHECK_OK)
        return status;
    BinaryOp op = expr->as.binary.op;
    if (left_ref.kind == NOLL_TYPE_REF_ARRAY || right_ref.kind == NOLL_TYPE_REF_ARRAY){
        diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, left_ref, right_ref);
        return TYPECHECK_TYPE_MISMATCH;
    }
    if ((left_ref.kind == NOLL_TYPE_REF_NOMINAL && noll_types_enum_tagged(left_ref.nominal_id)) ||
        (right_ref.kind == NOLL_TYPE_REF_NOMINAL && noll_types_enum_tagged(right_ref.nominal_id))){
        diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, left_ref, right_ref);
        return TYPECHECK_TYPE_MISMATCH;
    }
    if (left_ref.kind == NOLL_TYPE_REF_POINTER || right_ref.kind == NOLL_TYPE_REF_POINTER){
        int equality = op == BINARY_EQ || op == BINARY_NE;
        if (equality && left_ref.kind == NOLL_TYPE_REF_POINTER && right_ref.kind == NOLL_TYPE_REF_POINTER &&
            left_ref.scalar == right_ref.scalar){
            *out_type = scalar_ref(NOLL_TYPE_BOOL);
            return TYPECHECK_OK;
        }
        if (equality && ((left_ref.kind == NOLL_TYPE_REF_POINTER && right_ref.kind == NOLL_TYPE_REF_NULL) ||
                         (right_ref.kind == NOLL_TYPE_REF_POINTER && left_ref.kind == NOLL_TYPE_REF_NULL))){
            *out_type = scalar_ref(NOLL_TYPE_BOOL);
            return TYPECHECK_OK;
        }
        diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, left_ref, right_ref);
        return TYPECHECK_TYPE_MISMATCH;
    }
    if (left_ref.kind == NOLL_TYPE_REF_FUNC || right_ref.kind == NOLL_TYPE_REF_FUNC ||
        (left_ref.kind == NOLL_TYPE_REF_NULL && right_ref.kind == NOLL_TYPE_REF_FUNC) ||
        (right_ref.kind == NOLL_TYPE_REF_NULL && left_ref.kind == NOLL_TYPE_REF_FUNC)){
        int equality = op == BINARY_EQ || op == BINARY_NE;
        if (equality && left_ref.kind == NOLL_TYPE_REF_FUNC && right_ref.kind == NOLL_TYPE_REF_FUNC &&
            compatible(checker, left_ref, right_ref, 0)){
            *out_type = scalar_ref(NOLL_TYPE_BOOL);
            return TYPECHECK_OK;
        }
        if (equality && ((left_ref.kind == NOLL_TYPE_REF_FUNC && right_ref.kind == NOLL_TYPE_REF_NULL) ||
                         (right_ref.kind == NOLL_TYPE_REF_FUNC && left_ref.kind == NOLL_TYPE_REF_NULL))){
            *out_type = scalar_ref(NOLL_TYPE_BOOL);
            return TYPECHECK_OK;
        }
        diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, left_ref, right_ref);
        return TYPECHECK_TYPE_MISMATCH;
    }
    NollType left = left_ref.kind == NOLL_TYPE_REF_SCALAR ? left_ref.scalar : NOLL_TYPE_INVALID;
    NollType right = right_ref.kind == NOLL_TYPE_REF_SCALAR ? right_ref.scalar : NOLL_TYPE_INVALID;
    if (op == BINARY_AND || op == BINARY_OR){
        if (checker->typed){
            if (!scalar_compatible(checker, NOLL_TYPE_BOOL, left_ref, left_literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_BOOL), left_ref);
                return TYPECHECK_TYPE_MISMATCH;
            }
            if (!scalar_compatible(checker, NOLL_TYPE_BOOL, right_ref, right_literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_BOOL), right_ref);
                return TYPECHECK_TYPE_MISMATCH;
            }
            *out_type = scalar_ref(NOLL_TYPE_BOOL);
        } else {
            *out_type = scalar_ref(NOLL_TYPE_BOOL);
        }
        return TYPECHECK_OK;
    }
    if (op == BINARY_MOD){
        if (left == NOLL_TYPE_I64 && right == NOLL_TYPE_I64){
            *out_type = scalar_ref(NOLL_TYPE_I64);
            *out_literal = left_literal && right_literal;
            return TYPECHECK_OK;
        }
        diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_I64),
                  left != NOLL_TYPE_I64 ? left_ref : right_ref);
        return TYPECHECK_TYPE_MISMATCH;
    }
    if (op == BINARY_EQ || op == BINARY_NE || op == BINARY_LT ||
        op == BINARY_LE || op == BINARY_GT || op == BINARY_GE){
        if (!checker->typed){
            /* Legacy comparisons accept any numeric/boolean mix:
             * boolean values are the numbers 0 and 1 here. */
        } else if (!compatible(checker, left_ref, right_ref, right_literal) && !compatible(checker, right_ref, left_ref, left_literal)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, left_ref, right_ref);
            return TYPECHECK_TYPE_MISMATCH;
        }
        *out_type = scalar_ref(NOLL_TYPE_BOOL);
        return TYPECHECK_OK;
    }
    if (op == BINARY_POW){
        if (!scalar_compatible(checker, NOLL_TYPE_F64, left_ref, left_literal) || !scalar_compatible(checker, NOLL_TYPE_F64, right_ref, right_literal)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_F64),
                      left == NOLL_TYPE_I64 && !left_literal ? left_ref : right_ref);
            return TYPECHECK_TYPE_MISMATCH;
        }
        *out_type = scalar_ref(NOLL_TYPE_F64);
        return TYPECHECK_OK;
    }
    /* Arithmetic: both integer yields integer; an integer literal
     * adapts to a floating operand; anything else must already match. */
    if (left == NOLL_TYPE_I64 && right == NOLL_TYPE_I64){
        *out_type = scalar_ref(NOLL_TYPE_I64);
        *out_literal = left_literal && right_literal;
        return TYPECHECK_OK;
    }
    /* Char arithmetic promotes to i64 (C-style integer promotion). */
    if ((left == NOLL_TYPE_CHAR || right == NOLL_TYPE_CHAR) &&
        (left == NOLL_TYPE_CHAR || left == NOLL_TYPE_I64) &&
        (right == NOLL_TYPE_CHAR || right == NOLL_TYPE_I64)){
        *out_type = scalar_ref(NOLL_TYPE_I64);
        return TYPECHECK_OK;
    }
    if (left == NOLL_TYPE_F64 && right == NOLL_TYPE_F64){
        *out_type = scalar_ref(NOLL_TYPE_F64);
        return TYPECHECK_OK;
    }
    if (left == NOLL_TYPE_F64 && right == NOLL_TYPE_I64 && right_literal){
        *out_type = scalar_ref(NOLL_TYPE_F64);
        return TYPECHECK_OK;
    }
    if (left == NOLL_TYPE_I64 && left_literal && right == NOLL_TYPE_F64){
        *out_type = scalar_ref(NOLL_TYPE_F64);
        return TYPECHECK_OK;
    }
    if (!checker->typed && left == NOLL_TYPE_BOOL && right == NOLL_TYPE_F64){
        *out_type = scalar_ref(NOLL_TYPE_F64);
        return TYPECHECK_OK;
    }
    if (!checker->typed && left == NOLL_TYPE_F64 && right == NOLL_TYPE_BOOL){
        *out_type = scalar_ref(NOLL_TYPE_F64);
        return TYPECHECK_OK;
    }
    if (!checker->typed && (left == NOLL_TYPE_BOOL || right == NOLL_TYPE_BOOL)){
        NollType other = left == NOLL_TYPE_BOOL ? right : left;
        if (other == NOLL_TYPE_BOOL || other == NOLL_TYPE_F64){
            *out_type = scalar_ref(NOLL_TYPE_F64);
            return TYPECHECK_OK;
        }
        if (other == NOLL_TYPE_I64){
            *out_type = scalar_ref(NOLL_TYPE_F64);
            return TYPECHECK_OK;
        }
    }
    diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, left_ref, right_ref);
    return TYPECHECK_TYPE_MISMATCH;
}
static TypecheckStatus check_expr(Checker *checker, const Expr *expr, NollTypeRef *out_type, int *out_literal){
    *out_type = invalid_ref();
    *out_literal = 0;
    if (!expr){
        diag_expr(checker, TYPECHECK_INVALID_EXPRESSION, expr, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
        return TYPECHECK_INVALID_EXPRESSION;
    }
    switch (expr->kind){
    case EXPR_NUMBER:
        if (!expr->as.number.lexeme){
            diag_expr(checker, TYPECHECK_INVALID_EXPRESSION, expr, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
            return TYPECHECK_INVALID_EXPRESSION;
        }
        *out_type = scalar_ref(is_float_literal(expr->as.number.lexeme) ? NOLL_TYPE_F64 : NOLL_TYPE_I64);
        *out_literal = 1;
        return TYPECHECK_OK;
    case EXPR_BOOL:
        *out_type = scalar_ref(NOLL_TYPE_BOOL);
        *out_literal = 1;
        return TYPECHECK_OK;
    case EXPR_SYMBOL: {
        if (!expr->as.symbol.name || !expr->as.symbol.name[0]){
            diag_expr(checker, TYPECHECK_INVALID_EXPRESSION, expr, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
            return TYPECHECK_INVALID_EXPRESSION;
        }
        {
            const VarBinding *binding = var_lookup_binding(checker, expr->as.symbol.name);
            if (!binding){
                const FuncBinding *target = func_lookup(checker, expr->as.symbol.name);
                if (!target){
                    diag_expr(checker, TYPECHECK_UNDEFINED_VARIABLE, expr, invalid_ref(), invalid_ref());
                    return TYPECHECK_UNDEFINED_VARIABLE;
                }
                if (target->is_private && target->module_id != checker->current_module_id){
                    diag_expr(checker, TYPECHECK_PRIVATE_ACCESS, expr, invalid_ref(), invalid_ref());
                    return TYPECHECK_PRIVATE_ACCESS;
                }
                if (!target->is_extern && !target->is_top_level){
                    /* A nested function may capture its defining
                     * frame; a plain code address cannot carry that,
                     * and closures are not part of the language. */
                    diag_expr(checker, TYPECHECK_UNSUPPORTED_TYPE, expr, invalid_ref(), invalid_ref());
                    return TYPECHECK_UNSUPPORTED_TYPE;
                }
                int signature_id = target->parameter_count || 1
                    ? noll_types_func_register(target->parameter_types, target->parameter_count, target->return_type, target->is_extern) : -1;
                if (signature_id < 0){
                    diag_expr(checker, TYPECHECK_OUT_OF_MEMORY, expr, invalid_ref(), invalid_ref());
                    return TYPECHECK_OUT_OF_MEMORY;
                }
                *out_type = noll_type_ref_func(signature_id);
                return TYPECHECK_OK;
            }
            if (binding->is_private && binding->module_id != checker->current_module_id){
                diag_expr(checker, TYPECHECK_PRIVATE_ACCESS, expr, invalid_ref(), invalid_ref());
                return TYPECHECK_PRIVATE_ACCESS;
            }
            if (binding->type.kind == NOLL_TYPE_REF_ARRAY && binding->depth < checker->function_depth){
                diag_expr(checker, TYPECHECK_UNSUPPORTED_TYPE, expr, invalid_ref(), binding->type);
                return TYPECHECK_UNSUPPORTED_TYPE;
            }
            *out_type = binding->type;
        }
        return TYPECHECK_OK;
    }
    case EXPR_UNARY: {
        if (expr->as.unary.op == UNARY_ADDR){
            const Expr *operand_expr = expr->as.unary.operand;
            if (operand_expr->kind == EXPR_SYMBOL){
                NollTypeRef target = invalid_ref();
                int literal = 0;
                TypecheckStatus status = check_expr(checker, operand_expr, &target, &literal);
                if (status != TYPECHECK_OK)
                    return status;
                if (target.kind == NOLL_TYPE_REF_ARRAY)
                    *out_type = target.elem_nominal >= 0 ? noll_type_ref_pointer_nominal(target.elem_nominal, 0) : noll_type_ref_pointer(target.scalar, 0);
                else if (target.kind == NOLL_TYPE_REF_SCALAR)
                    *out_type = noll_type_ref_pointer(target.scalar, 0);
                else if (target.kind == NOLL_TYPE_REF_NOMINAL)
                    *out_type = noll_type_ref_pointer_nominal(target.nominal_id, 0);
                else {
                    diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, invalid_ref(), target);
                    return TYPECHECK_TYPE_MISMATCH;
                }
                return TYPECHECK_OK;
            }
            if (operand_expr->kind == EXPR_FIELD){
                NollTypeRef field_type = invalid_ref();
                int literal = 0;
                TypecheckStatus status = check_expr(checker, operand_expr, &field_type, &literal);
                if (status != TYPECHECK_OK)
                    return status;
                if (field_type.kind == NOLL_TYPE_REF_ARRAY)
                    *out_type = field_type.elem_nominal >= 0
                        ? noll_type_ref_pointer_nominal(field_type.elem_nominal, 0)
                        : noll_type_ref_pointer(field_type.scalar, 0);
                else if (field_type.kind == NOLL_TYPE_REF_NOMINAL)
                    *out_type = noll_type_ref_pointer_nominal(field_type.nominal_id, 0);
                else if (field_type.kind == NOLL_TYPE_REF_SCALAR)
                    *out_type = noll_type_ref_pointer(field_type.scalar, 0);
                else {
                    diag_expr(checker, TYPECHECK_UNSUPPORTED_TYPE, expr, invalid_ref(), field_type);
                    return TYPECHECK_UNSUPPORTED_TYPE;
                }
                return TYPECHECK_OK;
            }
            if (operand_expr->kind == EXPR_INDEX){
                NollTypeRef element = invalid_ref();
                int literal = 0;
                TypecheckStatus status = check_expr(checker, operand_expr, &element, &literal);
                if (status != TYPECHECK_OK)
                    return status;
                /* &a[i] on a whole array is mutable; through a const
                 * pointer it stays const (handled by index checking
                 * of the base in check_expr for the index node). */
                *out_type = noll_type_ref_pointer(element.scalar, 0);
                if (operand_expr->as.index.base->kind == EXPR_SYMBOL){
                    /* plain array variable: mutable pointer above */
                }
                return TYPECHECK_OK;
            }
            if (operand_expr->kind == EXPR_UNARY && operand_expr->as.unary.op == UNARY_DEREF){
                NollTypeRef pointer = invalid_ref();
                int literal = 0;
                TypecheckStatus status = check_expr(checker, operand_expr->as.unary.operand, &pointer, &literal);
                if (status != TYPECHECK_OK)
                    return status;
                if (pointer.kind != NOLL_TYPE_REF_POINTER){
                    diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, invalid_ref(), pointer);
                    return TYPECHECK_TYPE_MISMATCH;
                }
                *out_type = pointer;
                return TYPECHECK_OK;
            }
            diag_expr(checker, TYPECHECK_INVALID_EXPRESSION, expr, invalid_ref(), invalid_ref());
            return TYPECHECK_INVALID_EXPRESSION;
        }
        if (expr->as.unary.op == UNARY_DEREF){
            NollTypeRef pointer = invalid_ref();
            int literal = 0;
            TypecheckStatus status = check_expr(checker, expr->as.unary.operand, &pointer, &literal);
            if (status != TYPECHECK_OK)
                return status;
            if (pointer.kind != NOLL_TYPE_REF_POINTER){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr,
                          pointer.kind == NOLL_TYPE_REF_SCALAR ? noll_type_ref_pointer(pointer.scalar, 0) : invalid_ref(),
                          pointer);
                return TYPECHECK_TYPE_MISMATCH;
            }
            *out_type = scalar_ref(pointer.scalar);
            return TYPECHECK_OK;
        }
        NollTypeRef operand_ref = invalid_ref();
        int literal = 0;
        TypecheckStatus status = check_expr(checker, expr->as.unary.operand, &operand_ref, &literal);
        if (status != TYPECHECK_OK)
            return status;
        if (operand_ref.kind != NOLL_TYPE_REF_SCALAR){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_F64), operand_ref);
            return TYPECHECK_TYPE_MISMATCH;
        }
        NollType operand = operand_ref.scalar;
        if (expr->as.unary.op == UNARY_NOT){
            if (checker->typed && !scalar_compatible(checker, NOLL_TYPE_BOOL, operand_ref, literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_BOOL), operand_ref);
                return TYPECHECK_TYPE_MISMATCH;
            }
            *out_type = scalar_ref(NOLL_TYPE_BOOL);
            *out_literal = 0;
            return TYPECHECK_OK;
        }
        if (operand == NOLL_TYPE_BOOL && !checker->typed && expr->as.unary.op == UNARY_NEGATIVE){
            *out_type = scalar_ref(NOLL_TYPE_F64);
            *out_literal = 0;
            return TYPECHECK_OK;
        }
        if (operand == NOLL_TYPE_BOOL && checker->typed){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scalar_ref(NOLL_TYPE_I64), operand_ref);
            return TYPECHECK_TYPE_MISMATCH;
        }
        *out_type = operand_ref;
        *out_literal = literal;
        return TYPECHECK_OK;
    }
    case EXPR_CHAR:
        *out_type = scalar_ref(NOLL_TYPE_CHAR);
        *out_literal = 0;
        return TYPECHECK_OK;
    case EXPR_STRING:
        *out_type = noll_type_ref_pointer(NOLL_TYPE_CHAR, 1);
        *out_literal = 0;
        return TYPECHECK_OK;
    case EXPR_NULL: {
        NollTypeRef null_ref;
        null_ref.kind = NOLL_TYPE_REF_NULL;
        null_ref.scalar = NOLL_TYPE_INVALID;
        null_ref.pointee_const = 0;
        null_ref.array_length = 0;
        *out_type = null_ref;
        *out_literal = 1;
        return TYPECHECK_OK;
    }
    case EXPR_INDEX: {
        NollTypeRef base = invalid_ref();
        NollTypeRef index = invalid_ref();
        int base_literal = 0;
        int index_literal = 0;
        TypecheckStatus status = check_expr(checker, expr->as.index.base, &base, &base_literal);
        if (status != TYPECHECK_OK)
            return status;
        status = check_expr(checker, expr->as.index.index, &index, &index_literal);
        if (status != TYPECHECK_OK)
            return status;
        if (!scalar_compatible(checker, NOLL_TYPE_I64, index, index_literal)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr->as.index.index, scalar_ref(NOLL_TYPE_I64), index);
            return TYPECHECK_TYPE_MISMATCH;
        }
        if (base.kind == NOLL_TYPE_REF_ARRAY || base.kind == NOLL_TYPE_REF_POINTER){
            *out_type = scalar_ref(base.scalar);
            return TYPECHECK_OK;
        }
        diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, invalid_ref(), base);
        return TYPECHECK_TYPE_MISMATCH;
    }
    case EXPR_ARRAY_INIT:
        diag_expr(checker, TYPECHECK_INVALID_EXPRESSION, expr, invalid_ref(), invalid_ref());
        return TYPECHECK_INVALID_EXPRESSION;
    case EXPR_FIELD: {
        /* Enum variant access: Type.Variant where Type is not a variable. */
        if (expr->as.field.base->kind == EXPR_SYMBOL){
            const char *base_name = expr->as.field.base->as.symbol.name;
            const VarBinding *binding = var_lookup_binding(checker, base_name);
            if (!binding){
                int nominal_id = noll_types_find(base_name, strlen(base_name));
                const NollNominal *entry = nominal_id >= 0 ? noll_types_nominal(nominal_id) : NULL;
                if (entry && entry->is_enum){
                    const NollField *variant = noll_types_field(nominal_id, expr->as.field.field, strlen(expr->as.field.field));
                    if (!variant){
                        diag_expr(checker, TYPECHECK_UNDEFINED_VARIABLE, expr, invalid_ref(), invalid_ref());
                        return TYPECHECK_UNDEFINED_VARIABLE;
                    }
                    if (variant->payload_count){
                        diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, noll_type_ref_nominal(nominal_id), invalid_ref());
                        return TYPECHECK_TYPE_MISMATCH;
                    }
                    *out_type = noll_type_ref_nominal(nominal_id);
                    return TYPECHECK_OK;
                }
            }
        }
        NollTypeRef base = invalid_ref();
        int base_literal = 0;
        TypecheckStatus status = check_expr(checker, expr->as.field.base, &base, &base_literal);
        if (status != TYPECHECK_OK)
            return status;
        int nominal_id = -1;
        if (base.kind == NOLL_TYPE_REF_NOMINAL)
            nominal_id = base.nominal_id;
        else if (base.kind == NOLL_TYPE_REF_POINTER && base.pointee_nominal >= 0)
            nominal_id = base.pointee_nominal;
        if (nominal_id < 0){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, invalid_ref(), base);
            return TYPECHECK_TYPE_MISMATCH;
        }
        {
            const NollNominal *entry = noll_types_nominal(nominal_id);
            const NollField *field = entry ? noll_types_field(nominal_id, expr->as.field.field, strlen(expr->as.field.field)) : NULL;
            if (!field){
                diag_expr(checker, TYPECHECK_UNDEFINED_VARIABLE, expr, invalid_ref(), base);
                return TYPECHECK_UNDEFINED_VARIABLE;
            }
            *out_type = field->type;
        }
        return TYPECHECK_OK;
    }
    case EXPR_TRY: {
        NollTypeRef scrutinee_type = invalid_ref();
        int scrutinee_literal = 0;
        TypecheckStatus status = check_expr(checker, expr->as.try_expr.operand, &scrutinee_type, &scrutinee_literal);
        if (status != TYPECHECK_OK)
            return status;
        if (!checker->in_function || scrutinee_type.kind != NOLL_TYPE_REF_NOMINAL ||
            !noll_types_enum_tagged(scrutinee_type.nominal_id)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, invalid_ref(), scrutinee_type);
            return TYPECHECK_TYPE_MISMATCH;
        }
        const NollNominal *entry = noll_types_nominal(scrutinee_type.nominal_id);
        const NollField *ok_variant = noll_types_field(scrutinee_type.nominal_id, "Ok", 2);
        const NollField *err_variant = noll_types_field(scrutinee_type.nominal_id, "Err", 3);
        NollTypeRef return_type = checker->current_return;
        const NollNominal *return_entry = return_type.kind == NOLL_TYPE_REF_NOMINAL
            ? noll_types_nominal(return_type.nominal_id) : NULL;
        const NollField *return_err = return_entry ? noll_types_field(return_type.nominal_id, "Err", 3) : NULL;
        if (!entry || !ok_variant || !err_variant || ok_variant->payload_count != 1 ||
            err_variant->payload_count != 1 || !return_entry || !return_entry->is_enum ||
            !noll_types_enum_tagged(return_type.nominal_id) || !return_err || return_err->payload_count != 1 ||
            !compatible(checker, return_err->payload_types[0], err_variant->payload_types[0], 0)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, return_type, scrutinee_type);
            return TYPECHECK_TYPE_MISMATCH;
        }
        *out_type = ok_variant->payload_types[0];
        return TYPECHECK_OK;
    }
    case EXPR_VARIANT_CTOR: {
        const NollNominal *entry = noll_types_nominal(expr->as.variant_ctor.nominal_id);
        if (!entry || !entry->is_enum || !entry->defined){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, invalid_ref(), invalid_ref());
            return TYPECHECK_TYPE_MISMATCH;
        }
        if (!nominal_is_accessible(checker, expr->as.variant_ctor.nominal_id)){
            diag_expr(checker, TYPECHECK_PRIVATE_ACCESS, expr, invalid_ref(), invalid_ref());
            return TYPECHECK_PRIVATE_ACCESS;
        }
        const NollField *variant = noll_types_field(expr->as.variant_ctor.nominal_id,
            expr->as.variant_ctor.variant, strlen(expr->as.variant_ctor.variant));
        if (!variant){
            diag_expr(checker, TYPECHECK_UNDEFINED_VARIABLE, expr, invalid_ref(), invalid_ref());
            return TYPECHECK_UNDEFINED_VARIABLE;
        }
        if (expr->as.variant_ctor.argument_count != variant->payload_count){
            diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr, invalid_ref(), invalid_ref());
            return TYPECHECK_WRONG_ARGUMENT_COUNT;
        }
        for (size_t i = 0; i < variant->payload_count; i++){
            NollTypeRef payload = variant->payload_types[i];
            const Expr *arg_expr = expr->as.variant_ctor.arguments[i];
            if (payload.kind == NOLL_TYPE_REF_ARRAY && arg_expr->kind == EXPR_ARRAY_INIT){
                TypecheckStatus status = check_array_init_elements(checker, arg_expr, payload);
                if (status != TYPECHECK_OK)
                    return status;
                continue;
            }
            NollTypeRef arg_type = invalid_ref();
            int literal = 0;
            TypecheckStatus status = check_expr(checker, arg_expr, &arg_type, &literal);
            if (status != TYPECHECK_OK)
                return status;
            if (!compatible(checker, payload, arg_type, literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, arg_expr, payload, arg_type);
                return TYPECHECK_TYPE_MISMATCH;
            }
        }
        *out_type = noll_type_ref_nominal(expr->as.variant_ctor.nominal_id);
        return TYPECHECK_OK;
    }
    case EXPR_MATCH: {
        NollTypeRef scrutinee_type = invalid_ref();
        int scrutinee_literal = 0;
        TypecheckStatus status = check_expr(checker, expr->as.match.scrutinee, &scrutinee_type, &scrutinee_literal);
        if (status != TYPECHECK_OK)
            return status;
        const NollNominal *entry = scrutinee_type.kind == NOLL_TYPE_REF_NOMINAL
            ? noll_types_nominal(scrutinee_type.nominal_id) : NULL;
        if (!entry || !entry->is_enum){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, invalid_ref(), scrutinee_type);
            return TYPECHECK_TYPE_MISMATCH;
        }
        if (!expr->as.match.arm_count){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scrutinee_type, invalid_ref());
            return TYPECHECK_TYPE_MISMATCH;
        }
        unsigned char *covered = calloc(entry->field_count ? entry->field_count : 1, sizeof(*covered));
        if (!covered)
            return TYPECHECK_OUT_OF_MEMORY;
        int wildcard_seen = 0;
        NollTypeRef result_type = invalid_ref();
        int have_result = 0;
        for (size_t a = 0; a < expr->as.match.arm_count && status == TYPECHECK_OK; a++){
            const MatchArm *arm = &expr->as.match.arms[a];
            const NollField *variant = NULL;
            size_t variant_index = 0;
            if (arm->wildcard){
                wildcard_seen = 1;
            } else {
                if (arm->nominal_id != scrutinee_type.nominal_id){
                    diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr->as.match.arms[a].result, scrutinee_type, invalid_ref());
                    status = TYPECHECK_TYPE_MISMATCH;
                    break;
                }
                variant = noll_types_field(arm->nominal_id, arm->variant, strlen(arm->variant));
                if (!variant){
                    diag_expr(checker, TYPECHECK_UNDEFINED_VARIABLE, expr, invalid_ref(), invalid_ref());
                    status = TYPECHECK_UNDEFINED_VARIABLE;
                    break;
                }
                variant_index = (size_t)(variant - entry->fields);
                covered[variant_index] = 1;
                if (arm->binding_count != variant->payload_count){
                    diag_expr(checker, TYPECHECK_WRONG_ARGUMENT_COUNT, expr->as.match.arms[a].result, invalid_ref(), invalid_ref());
                    status = TYPECHECK_WRONG_ARGUMENT_COUNT;
                    break;
                }
                for (size_t b = 0; b < arm->binding_count && status == TYPECHECK_OK; b++){
                    if (strcmp(arm->bindings[b], "_") == 0)
                        continue;
                    for (size_t ob = 0; ob < b; ob++){
                        if (strcmp(arm->bindings[ob], arm->bindings[b]) == 0){
                            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr->as.match.arms[a].result, invalid_ref(), invalid_ref());
                            status = TYPECHECK_TYPE_MISMATCH;
                            break;
                        }
                    }
                }
                if (status != TYPECHECK_OK)
                    break;
            }
            if (!var_scope_enter(checker)){
                status = TYPECHECK_OUT_OF_MEMORY;
                break;
            }
            if (variant){
                for (size_t b = 0; b < arm->binding_count && status == TYPECHECK_OK; b++){
                    if (strcmp(arm->bindings[b], "_") == 0)
                        continue;
                    if (!var_declare(checker, arm->bindings[b], variant->payload_types[b])){
                        diag_expr(checker, TYPECHECK_OUT_OF_MEMORY, arm->result, invalid_ref(), invalid_ref());
                        status = TYPECHECK_OUT_OF_MEMORY;
                    }
                }
            }
            NollTypeRef arm_type = invalid_ref();
            int arm_literal = 0;
            if (status == TYPECHECK_OK)
                status = check_expr(checker, arm->result, &arm_type, &arm_literal);
            var_scope_exit(checker);
            if (status != TYPECHECK_OK)
                break;
            if (!have_result){
                result_type = arm_type;
                have_result = 1;
            } else if (!compatible(checker, result_type, arm_type, arm_literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, arm->result, result_type, arm_type);
                status = TYPECHECK_TYPE_MISMATCH;
                break;
            }
        }
        if (status == TYPECHECK_OK && !wildcard_seen){
            for (size_t i = 0; i < entry->field_count; i++){
                if (!covered[i]){
                    diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, scrutinee_type, invalid_ref());
                    status = TYPECHECK_TYPE_MISMATCH;
                    break;
                }
            }
        }
        free(covered);
        if (status != TYPECHECK_OK)
            return status;
        *out_type = result_type;
        return TYPECHECK_OK;
    }
    case EXPR_STRUCT_INIT: {
        const NollNominal *entry = noll_types_nominal(expr->as.struct_init.nominal_id);
        if (!entry || entry->is_enum){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, invalid_ref(), invalid_ref());
            return TYPECHECK_TYPE_MISMATCH;
        }
        if (!nominal_is_accessible(checker, expr->as.struct_init.nominal_id)){
            diag_expr(checker, TYPECHECK_PRIVATE_ACCESS, expr, invalid_ref(), invalid_ref());
            return TYPECHECK_PRIVATE_ACCESS;
        }
        /* Each initializer field must exist, appear once, and every
         * struct field must be present (unions take exactly one). */
        for (size_t i = 0; i < expr->as.struct_init.field_count; i++){
            const char *fname = expr->as.struct_init.field_names[i];
            const NollField *field = noll_types_field(expr->as.struct_init.nominal_id, fname, strlen(fname));
            if (!field){
                diag_expr(checker, TYPECHECK_UNDEFINED_VARIABLE, expr, invalid_ref(), invalid_ref());
                return TYPECHECK_UNDEFINED_VARIABLE;
            }
            for (size_t j = 0; j < i; j++){
                if (strcmp(expr->as.struct_init.field_names[j], fname) == 0){
                    diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, invalid_ref(), invalid_ref());
                    return TYPECHECK_TYPE_MISMATCH;
                }
            }
            if (field->type.kind == NOLL_TYPE_REF_ARRAY &&
                expr->as.struct_init.values[i]->kind == EXPR_ARRAY_INIT){
                TypecheckStatus status = check_array_init_elements(checker, expr->as.struct_init.values[i], field->type);
                if (status != TYPECHECK_OK)
                    return status;
                continue;
            }
            NollTypeRef value_type = invalid_ref();
            int value_literal = 0;
            TypecheckStatus status = check_expr(checker, expr->as.struct_init.values[i], &value_type, &value_literal);
            if (status != TYPECHECK_OK)
                return status;
            if (!compatible(checker, field->type, value_type, value_literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr->as.struct_init.values[i], field->type, value_type);
                return TYPECHECK_TYPE_MISMATCH;
            }
        }
        if (!entry->is_union && expr->as.struct_init.field_count != entry->field_count){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, noll_type_ref_nominal(expr->as.struct_init.nominal_id), invalid_ref());
            return TYPECHECK_TYPE_MISMATCH;
        }
        if (entry->is_union && expr->as.struct_init.field_count != 1){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, noll_type_ref_nominal(expr->as.struct_init.nominal_id), invalid_ref());
            return TYPECHECK_TYPE_MISMATCH;
        }
        *out_type = noll_type_ref_nominal(expr->as.struct_init.nominal_id);
        return TYPECHECK_OK;
    }
    case EXPR_SIZEOF: {
        size_t size = 0;
        size_t alignment = 0;
        if (!noll_type_ref_size_align(expr->as.type_size.type, &size, &alignment)){
            diag_expr(checker, TYPECHECK_UNSUPPORTED_TYPE, expr, invalid_ref(), expr->as.type_size.type);
            return TYPECHECK_UNSUPPORTED_TYPE;
        }
        if (expr->as.type_size.mode == 2){
            if (expr->as.type_size.type.nominal_id < 0){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, expr, invalid_ref(), expr->as.type_size.type);
                return TYPECHECK_TYPE_MISMATCH;
            }
            const NollField *field = noll_types_field(expr->as.type_size.type.nominal_id,
                expr->as.type_size.field_name, strlen(expr->as.type_size.field_name));
            if (!field){
                diag_expr(checker, TYPECHECK_UNDEFINED_VARIABLE, expr, invalid_ref(), invalid_ref());
                return TYPECHECK_UNDEFINED_VARIABLE;
            }
        }
        *out_type = scalar_ref(NOLL_TYPE_I64);
        *out_literal = 1;
        return TYPECHECK_OK;
    }
    case EXPR_BINARY:
        return check_binary(checker, expr, out_type, out_literal);
    case EXPR_CALL:
        return check_call(checker, expr, out_type, out_literal);
    }
    diag_expr(checker, TYPECHECK_INVALID_EXPRESSION, expr, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
    return TYPECHECK_INVALID_EXPRESSION;
}
static TypecheckStatus check_block(Checker *checker, const Stmt *stmt){
    if (!var_scope_enter(checker) || !func_scope_enter(checker)){
        diag_stmt(checker, TYPECHECK_OUT_OF_MEMORY, stmt, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
        return TYPECHECK_OUT_OF_MEMORY;
    }
    TypecheckStatus status = TYPECHECK_OK;
    for (size_t i = 0; i < stmt->as.block.statement_count && status == TYPECHECK_OK; i++){
        const Stmt *child = stmt->as.block.statements[i];
        if (child && child->kind == STMT_FUNCTION && !func_declare(checker, child)){
            diag_stmt(checker, TYPECHECK_OUT_OF_MEMORY, child, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
            status = TYPECHECK_OUT_OF_MEMORY;
        }
    }
    for (size_t i = 0; i < stmt->as.block.statement_count && status == TYPECHECK_OK; i++)
        status = check_stmt(checker, stmt->as.block.statements[i]);
    func_scope_exit(checker);
    var_scope_exit(checker);
    return status;
}
static TypecheckStatus check_array_init_elements(Checker *checker, const Expr *init, NollTypeRef array_type){
    if (init->kind != EXPR_ARRAY_INIT){
        NollTypeRef actual = invalid_ref();
        int literal = 0;
        TypecheckStatus status = check_expr(checker, init, &actual, &literal);
        if (status != TYPECHECK_OK)
            return status;
        if (!noll_type_ref_equal(array_type, actual)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, init, array_type, actual);
            return TYPECHECK_TYPE_MISMATCH;
        }
        return TYPECHECK_OK;
    }
    if (init->as.array_init.element_count != array_type.array_length){
        diag_expr(checker, TYPECHECK_TYPE_MISMATCH, init, array_type, noll_type_ref_array(array_type.scalar, init->as.array_init.element_count));
        return TYPECHECK_TYPE_MISMATCH;
    }
    for (size_t i = 0; i < init->as.array_init.element_count; i++){
        NollTypeRef element = invalid_ref();
        int literal = 0;
        TypecheckStatus status = check_expr(checker, init->as.array_init.elements[i], &element, &literal);
        if (status != TYPECHECK_OK)
            return status;
        if (!scalar_compatible(checker, array_type.scalar, element, literal)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, init->as.array_init.elements[i], scalar_ref(array_type.scalar), element);
            return TYPECHECK_TYPE_MISMATCH;
        }
    }
    return TYPECHECK_OK;
}
static TypecheckStatus check_function_body_implicit(Checker *checker, const Stmt *body, NollTypeRef return_type){
    if (noll_type_ref_is_invalid(return_type))
        return TYPECHECK_OK;
    const Stmt *last = body;
    if (body->kind == STMT_BLOCK){
        if (!body->as.block.statement_count)
            return TYPECHECK_OK;
        last = body->as.block.statements[body->as.block.statement_count - 1];
    }
    if (!last || last->kind != STMT_EXPRESSION)
        return TYPECHECK_OK;
    /* Re-checking the expression is side-effect free in the checker
     * and keeps the implicit-value rule in one place. */
    NollTypeRef type = invalid_ref();
    int literal = 0;
    TypecheckStatus status = check_expr(checker, last->as.expression, &type, &literal);
    if (status != TYPECHECK_OK)
        return status;
    if (!compatible(checker, return_type, type, literal)){
        diag_expr(checker, TYPECHECK_TYPE_MISMATCH, last->as.expression, return_type, type);
        return TYPECHECK_TYPE_MISMATCH;
    }
    return TYPECHECK_OK;
}
static TypecheckStatus check_stmt_inner(Checker *checker, const Stmt *stmt);
static TypecheckStatus check_stmt(Checker *checker, const Stmt *stmt){
    if (!stmt){
        diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
        return TYPECHECK_INVALID_EXPRESSION;
    }
    int prev_mod = checker->current_module_id;
    checker->current_module_id = stmt->module_id;
    TypecheckStatus status = check_stmt_inner(checker, stmt);
    checker->current_module_id = prev_mod;
    return status;
}
static TypecheckStatus check_stmt_inner(Checker *checker, const Stmt *stmt){
    switch (stmt->kind){
    case STMT_EXPRESSION: {
        NollTypeRef type = invalid_ref();
        int literal = 0;
        return check_expr(checker, stmt->as.expression, &type, &literal);
    }
    case STMT_LET: {
        if (!stmt->as.let.name || !stmt->as.let.name[0] || !stmt->as.let.initializer){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_INVALID_EXPRESSION;
        }
        TypecheckStatus status = check_annotation(checker, stmt, stmt->as.let.type);
        if (status != TYPECHECK_OK)
            return status;
        NollTypeRef declared = stmt->as.let.type;
        int has_annotation = !noll_type_ref_is_invalid(declared);
        if (has_annotation && declared.kind == NOLL_TYPE_REF_ARRAY){
            status = check_array_init_elements(checker, stmt->as.let.initializer, declared);
            if (status != TYPECHECK_OK)
                return status;
        } else {
            NollTypeRef type = invalid_ref();
            int literal = 0;
            status = check_expr(checker, stmt->as.let.initializer, &type, &literal);
            if (status != TYPECHECK_OK)
                return status;
            if (has_annotation && !compatible(checker, declared, type, literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.let.initializer, declared, type);
                return TYPECHECK_TYPE_MISMATCH;
            }
            if (!has_annotation)
                declared = (type.kind == NOLL_TYPE_REF_FUNC || type.kind == NOLL_TYPE_REF_NOMINAL ||
                            type.kind == NOLL_TYPE_REF_POINTER || type.kind == NOLL_TYPE_REF_ARRAY)
                    ? type : scalar_ref(NOLL_TYPE_F64);
        }
        if (!var_declare(checker, stmt->as.let.name, declared)){
            diag_stmt(checker, TYPECHECK_OUT_OF_MEMORY, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_OUT_OF_MEMORY;
        }
        var_set_visibility(checker, stmt->as.let.name, stmt->is_private, stmt->module_id);
        return TYPECHECK_OK;
    }
    case STMT_EXTERN: {
        if (!stmt->as.function.name || !stmt->as.function.name[0]){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_INVALID_EXPRESSION;
        }
        size_t count = stmt->as.function.parameter_count;
        if (count && !stmt->as.function.parameters){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_INVALID_EXPRESSION;
        }
        if (func_lookup(checker, stmt->as.function.name)){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_INVALID_EXPRESSION;
        }
        for (size_t i = 0; i < count; i++){
            if (!stmt->as.function.parameters[i] || !stmt->as.function.parameters[i][0]){
                diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
                return TYPECHECK_INVALID_EXPRESSION;
            }
            for (size_t j = 0; j < i; j++){
                if (strcmp(stmt->as.function.parameters[j], stmt->as.function.parameters[i]) == 0){
                    diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
                    return TYPECHECK_INVALID_EXPRESSION;
                }
            }
            if (!stmt->as.function.parameter_types || noll_type_ref_is_invalid(stmt->as.function.parameter_types[i]) ){
                diag_stmt(checker, TYPECHECK_UNSUPPORTED_TYPE, stmt, invalid_ref(),
                          stmt->as.function.parameter_types ? stmt->as.function.parameter_types[i] : invalid_ref());
                return TYPECHECK_UNSUPPORTED_TYPE;
            }
            TypecheckStatus status = check_annotation(checker, stmt, stmt->as.function.parameter_types[i]);
            if (status != TYPECHECK_OK)
                return status;
        }
        if (noll_type_ref_is_invalid(stmt->as.function.return_type) ){
            diag_stmt(checker, TYPECHECK_UNSUPPORTED_TYPE, stmt, invalid_ref(), stmt->as.function.return_type);
            return TYPECHECK_UNSUPPORTED_TYPE;
        }
        if (!ref_is(stmt->as.function.return_type, NOLL_TYPE_VOID)){
            TypecheckStatus status = check_annotation(checker, stmt, stmt->as.function.return_type);
            if (status != TYPECHECK_OK)
                return status;
        }
        if (!func_declare(checker, stmt)){
            diag_stmt(checker, TYPECHECK_OUT_OF_MEMORY, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_OUT_OF_MEMORY;
        }
        return TYPECHECK_OK;
    }
    case STMT_AGGREGATE: {
        noll_types_set_visibility(stmt->as.aggregate.nominal_id, stmt->is_private, stmt->module_id);
        const NollNominal *entry = noll_types_nominal(stmt->as.aggregate.nominal_id);
        if (!entry || entry->duplicate){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_INVALID_EXPRESSION;
        }
        if (entry->is_enum){
            for (size_t i = 0; i < entry->field_count; i++){
                for (size_t j = 0; j < i; j++){
                    if (strcmp(entry->fields[j].name, entry->fields[i].name) == 0){
                        diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
                        return TYPECHECK_INVALID_EXPRESSION;
                    }
                }
            }
            if (!noll_type_is_integer(stmt->as.aggregate.underlying) ||
                !noll_type_lowering_supported(stmt->as.aggregate.underlying)){
                diag_stmt(checker, TYPECHECK_UNSUPPORTED_TYPE, stmt, invalid_ref(), scalar_ref(stmt->as.aggregate.underlying));
                return TYPECHECK_UNSUPPORTED_TYPE;
            }
        } else {
            for (size_t i = 0; i < entry->field_count; i++){
                for (size_t j = 0; j < i; j++){
                    if (strcmp(entry->fields[j].name, entry->fields[i].name) == 0){
                        diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
                        return TYPECHECK_INVALID_EXPRESSION;
                    }
                }
                TypecheckStatus status = check_annotation(checker, stmt, entry->fields[i].type);
                if (status != TYPECHECK_OK)
                    return status;
            }
            if (!noll_types_layout(stmt->as.aggregate.nominal_id)){
                diag_stmt(checker, TYPECHECK_UNSUPPORTED_TYPE, stmt, invalid_ref(), noll_type_ref_nominal(stmt->as.aggregate.nominal_id));
                return TYPECHECK_UNSUPPORTED_TYPE;
            }
        }
        return TYPECHECK_OK;
    }
    case STMT_FUNCTION: {
        if (!stmt->as.function.name || !stmt->as.function.name[0] || !stmt->as.function.body){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
            return TYPECHECK_INVALID_EXPRESSION;
        }
        size_t count = stmt->as.function.parameter_count;
        if (count && !stmt->as.function.parameters){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
            return TYPECHECK_INVALID_EXPRESSION;
        }
        for (size_t i = 0; i < count; i++){
            if (!stmt->as.function.parameters[i] || !stmt->as.function.parameters[i][0]){
                diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
                return TYPECHECK_INVALID_EXPRESSION;
            }
            for (size_t j = 0; j < i; j++){
                if (strcmp(stmt->as.function.parameters[j], stmt->as.function.parameters[i]) == 0){
                    diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
                    return TYPECHECK_INVALID_EXPRESSION;
                }
            }
            if (stmt->as.function.parameter_types){
                TypecheckStatus status = check_annotation(checker, stmt, stmt->as.function.parameter_types[i]);
                if (status != TYPECHECK_OK)
                    return status;
            }
        }
        TypecheckStatus status;
        if (ref_is(stmt->as.function.return_type, NOLL_TYPE_I32) &&
            strcmp(stmt->as.function.name, "main") == 0 && !checker->in_function && count != 0){
            diag_stmt(checker, TYPECHECK_UNSUPPORTED_TYPE, stmt, invalid_ref(), scalar_ref(NOLL_TYPE_I32));
            return TYPECHECK_UNSUPPORTED_TYPE;
        } else if (ref_is(stmt->as.function.return_type, NOLL_TYPE_VOID)) {
            status = TYPECHECK_OK;
        } else {
            status = check_annotation(checker, stmt, stmt->as.function.return_type);
            if (status != TYPECHECK_OK)
                return status;
        }
        {
            const FuncBinding *existing = func_lookup(checker, stmt->as.function.name);
            if (existing && existing->is_extern){
                diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
                return TYPECHECK_INVALID_EXPRESSION;
            }
        }
        if (!func_declare(checker, stmt)){
            diag_stmt(checker, TYPECHECK_OUT_OF_MEMORY, stmt, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
            return TYPECHECK_OUT_OF_MEMORY;
        }
        NollTypeRef saved_return = checker->current_return;
        int saved_depth = checker->function_depth;
        const char *saved_function = checker->current_function;
        int saved_in_function = checker->in_function;
        int saved_typed = checker->typed;
        int saved_loop_depth = checker->loop_depth;
        int fn_typed = checker->typed || !noll_type_ref_is_invalid(stmt->as.function.return_type);
        for (size_t pi = 0; pi < count && !fn_typed; pi++){
            if (stmt->as.function.parameter_types && !noll_type_ref_is_invalid(stmt->as.function.parameter_types[pi]))
                fn_typed = 1;
        }
        checker->current_return = stmt->as.function.return_type;
        checker->current_function = stmt->as.function.name;
        checker->in_function = 1;
        checker->typed = fn_typed;
        checker->loop_depth = 0;
        checker->function_depth++;
        if (!var_scope_enter(checker)){
            checker->current_return = saved_return;
            checker->current_function = saved_function;
            checker->in_function = saved_in_function;
            checker->typed = saved_typed;
            checker->loop_depth = saved_loop_depth;
            checker->function_depth = saved_depth;
            diag_stmt(checker, TYPECHECK_OUT_OF_MEMORY, stmt, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
            return TYPECHECK_OUT_OF_MEMORY;
        }
        status = TYPECHECK_OK;
        for (size_t i = 0; i < count && status == TYPECHECK_OK; i++){
            if (!var_declare(checker, stmt->as.function.parameters[i], parameter_type_of(stmt, i))){
                diag_stmt(checker, TYPECHECK_OUT_OF_MEMORY, stmt, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
                status = TYPECHECK_OUT_OF_MEMORY;
            }
        }
        if (status == TYPECHECK_OK)
            status = check_stmt(checker, stmt->as.function.body);
        if (status == TYPECHECK_OK)
            status = check_function_body_implicit(checker, stmt->as.function.body, stmt->as.function.return_type);
        var_scope_exit(checker);
        checker->current_return = saved_return;
        checker->current_function = saved_function;
        checker->in_function = saved_in_function;
        checker->typed = saved_typed;
        checker->loop_depth = saved_loop_depth;
        checker->function_depth = saved_depth;
        return status;
    }
    case STMT_BLOCK:
        return check_block(checker, stmt);
    case STMT_IF: {
        NollTypeRef type = invalid_ref();
        int literal = 0;
        TypecheckStatus status = check_expr(checker, stmt->as.if_statement.condition, &type, &literal);
        if (status != TYPECHECK_OK)
            return status;
        if (checker->typed && !ref_is(type, NOLL_TYPE_BOOL)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.if_statement.condition, scalar_ref(NOLL_TYPE_BOOL), type);
            return TYPECHECK_TYPE_MISMATCH;
        }
        status = check_stmt(checker, stmt->as.if_statement.then_branch);
        if (status != TYPECHECK_OK)
            return status;
        if (stmt->as.if_statement.else_branch)
            return check_stmt(checker, stmt->as.if_statement.else_branch);
        return TYPECHECK_OK;
    }
    case STMT_WHILE: {
        NollTypeRef type = invalid_ref();
        int literal = 0;
        TypecheckStatus status = check_expr(checker, stmt->as.while_statement.condition, &type, &literal);
        if (status != TYPECHECK_OK)
            return status;
        if (checker->typed && !ref_is(type, NOLL_TYPE_BOOL)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.while_statement.condition, scalar_ref(NOLL_TYPE_BOOL), type);
            return TYPECHECK_TYPE_MISMATCH;
        }
        checker->loop_depth++;
        status = check_stmt(checker, stmt->as.while_statement.body);
        checker->loop_depth--;
        return status;
    }
    case STMT_FOR: {
        if (!var_scope_enter(checker))
            return TYPECHECK_OUT_OF_MEMORY;
        TypecheckStatus status = TYPECHECK_OK;
        if (stmt->as.for_statement.init)
            status = check_stmt(checker, stmt->as.for_statement.init);
        if (status == TYPECHECK_OK && stmt->as.for_statement.condition){
            NollTypeRef type = invalid_ref();
            int literal = 0;
            status = check_expr(checker, stmt->as.for_statement.condition, &type, &literal);
            if (status == TYPECHECK_OK && checker->typed && !ref_is(type, NOLL_TYPE_BOOL)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.for_statement.condition, scalar_ref(NOLL_TYPE_BOOL), type);
                status = TYPECHECK_TYPE_MISMATCH;
            }
        }
        if (status == TYPECHECK_OK){
            checker->loop_depth++;
            status = check_stmt(checker, stmt->as.for_statement.body);
            checker->loop_depth--;
        }
        if (status == TYPECHECK_OK && stmt->as.for_statement.step)
            status = check_stmt(checker, stmt->as.for_statement.step);
        var_scope_exit(checker);
        return status;
    }
    case STMT_BREAK:
    case STMT_CONTINUE:
        if (checker->loop_depth <= 0 || checker->defer_depth > 0){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_INVALID_EXPRESSION;
        }
        return TYPECHECK_OK;
    case STMT_DEFER: {
        checker->defer_depth++;
        TypecheckStatus ds = check_stmt(checker, stmt->as.defer_stmt.stmt);
        checker->defer_depth--;
        return ds;
    }
    case STMT_ASSIGN: {
        if (!stmt->as.assign.name || !stmt->as.assign.name[0] || !stmt->as.assign.value){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_INVALID_EXPRESSION;
        }
        NollTypeRef declared = invalid_ref();
        if (!var_lookup(checker, stmt->as.assign.name, &declared)){
            diag_stmt(checker, TYPECHECK_UNDEFINED_VARIABLE, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_UNDEFINED_VARIABLE;
        }
        if (declared.kind == NOLL_TYPE_REF_ARRAY){
            return check_array_init_elements(checker, stmt->as.assign.value, declared);
        }
        NollTypeRef type = invalid_ref();
        int literal = 0;
        TypecheckStatus status = check_expr(checker, stmt->as.assign.value, &type, &literal);
        if (status != TYPECHECK_OK)
            return status;
        if (!compatible(checker, declared, type, literal)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.assign.value, declared, type);
            return TYPECHECK_TYPE_MISMATCH;
        }
        return TYPECHECK_OK;
    }
    case STMT_ASSIGN_FIELD: {
        if (!stmt->as.assign_field.base || !stmt->as.assign_field.field || !stmt->as.assign_field.value){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_INVALID_EXPRESSION;
        }
        NollTypeRef base = invalid_ref();
        int base_literal = 0;
        TypecheckStatus status = check_expr(checker, stmt->as.assign_field.base, &base, &base_literal);
        if (status != TYPECHECK_OK)
            return status;
        int nominal_id = -1;
        if (base.kind == NOLL_TYPE_REF_NOMINAL)
            nominal_id = base.nominal_id;
        else if (base.kind == NOLL_TYPE_REF_POINTER && base.pointee_nominal >= 0){
            nominal_id = base.pointee_nominal;
            if (base.pointee_const){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.assign_field.base,
                          noll_type_ref_pointer_nominal(nominal_id, 0), base);
                return TYPECHECK_TYPE_MISMATCH;
            }
        }
        if (nominal_id < 0){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.assign_field.base, invalid_ref(), base);
            return TYPECHECK_TYPE_MISMATCH;
        }
        {
            const NollField *field = noll_types_field(nominal_id, stmt->as.assign_field.field, strlen(stmt->as.assign_field.field));
            if (!field){
                diag_expr(checker, TYPECHECK_UNDEFINED_VARIABLE, stmt->as.assign_field.base, invalid_ref(), base);
                return TYPECHECK_UNDEFINED_VARIABLE;
            }
            if (field->type.kind == NOLL_TYPE_REF_ARRAY && stmt->as.assign_field.value->kind == EXPR_ARRAY_INIT)
                return check_array_init_elements(checker, stmt->as.assign_field.value, field->type);
            NollTypeRef value_type = invalid_ref();
            int value_literal = 0;
            status = check_expr(checker, stmt->as.assign_field.value, &value_type, &value_literal);
            if (status != TYPECHECK_OK)
                return status;
            if (!compatible(checker, field->type, value_type, value_literal)){
                diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.assign_field.value, field->type, value_type);
                return TYPECHECK_TYPE_MISMATCH;
            }
        }
        return TYPECHECK_OK;
    }
    case STMT_ASSIGN_DEREF: {
        if (!stmt->as.assign_deref.pointer || !stmt->as.assign_deref.value){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_INVALID_EXPRESSION;
        }
        NollTypeRef pointer = invalid_ref();
        int literal = 0;
        TypecheckStatus status = check_expr(checker, stmt->as.assign_deref.pointer, &pointer, &literal);
        if (status != TYPECHECK_OK)
            return status;
        if (pointer.kind != NOLL_TYPE_REF_POINTER){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.assign_deref.pointer,
                      pointer.kind == NOLL_TYPE_REF_SCALAR ? noll_type_ref_pointer(pointer.scalar, 0) : invalid_ref(), pointer);
            return TYPECHECK_TYPE_MISMATCH;
        }
        if (pointer.pointee_const){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.assign_deref.pointer,
                      noll_type_ref_pointer(pointer.scalar, 0), pointer);
            return TYPECHECK_TYPE_MISMATCH;
        }
        NollTypeRef value_type = invalid_ref();
        int value_literal = 0;
        status = check_expr(checker, stmt->as.assign_deref.value, &value_type, &value_literal);
        if (status != TYPECHECK_OK)
            return status;
        if (!scalar_compatible(checker, pointer.scalar, value_type, value_literal)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.assign_deref.value, scalar_ref(pointer.scalar), value_type);
            return TYPECHECK_TYPE_MISMATCH;
        }
        return TYPECHECK_OK;
    }
    case STMT_ASSIGN_INDEX: {
        if (!stmt->as.assign_index.base || !stmt->as.assign_index.index || !stmt->as.assign_index.value){
            diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, invalid_ref(), invalid_ref());
            return TYPECHECK_INVALID_EXPRESSION;
        }
        /* Reuse index checking by synthesizing the read type through
         * the same rules as EXPR_INDEX. */
        NollTypeRef base = invalid_ref();
        int base_literal = 0;
        TypecheckStatus status = check_expr(checker, stmt->as.assign_index.base, &base, &base_literal);
        if (status != TYPECHECK_OK)
            return status;
        if (base.kind == NOLL_TYPE_REF_POINTER && base.pointee_const){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.assign_index.base,
                      noll_type_ref_pointer(base.scalar, 0), base);
            return TYPECHECK_TYPE_MISMATCH;
        }
        if (base.kind != NOLL_TYPE_REF_ARRAY && base.kind != NOLL_TYPE_REF_POINTER){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.assign_index.base, invalid_ref(), base);
            return TYPECHECK_TYPE_MISMATCH;
        }
        NollTypeRef index = invalid_ref();
        int index_literal = 0;
        status = check_expr(checker, stmt->as.assign_index.index, &index, &index_literal);
        if (status != TYPECHECK_OK)
            return status;
        if (!scalar_compatible(checker, NOLL_TYPE_I64, index, index_literal)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.assign_index.index, scalar_ref(NOLL_TYPE_I64), index);
            return TYPECHECK_TYPE_MISMATCH;
        }
        NollTypeRef value_type = invalid_ref();
        int value_literal = 0;
        status = check_expr(checker, stmt->as.assign_index.value, &value_type, &value_literal);
        if (status != TYPECHECK_OK)
            return status;
        if (!scalar_compatible(checker, base.scalar, value_type, value_literal)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.assign_index.value, scalar_ref(base.scalar), value_type);
            return TYPECHECK_TYPE_MISMATCH;
        }
        return TYPECHECK_OK;
    }
    case STMT_RETURN: {
        if (!checker->in_function || checker->defer_depth > 0){
            diag_stmt(checker, TYPECHECK_INVALID_RETURN, stmt, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
            return TYPECHECK_INVALID_RETURN;
        }
        if (!stmt->as.return_statement.value){
            if (!noll_type_ref_is_invalid(checker->current_return)){
                diag_stmt(checker, TYPECHECK_TYPE_MISMATCH, stmt, checker->current_return, scalar_ref(NOLL_TYPE_VOID));
                return TYPECHECK_TYPE_MISMATCH;
            }
            return TYPECHECK_OK;
        }
        NollTypeRef type = invalid_ref();
        int literal = 0;
        TypecheckStatus status = check_expr(checker, stmt->as.return_statement.value, &type, &literal);
        if (status != TYPECHECK_OK)
            return status;
        if (!noll_type_ref_is_invalid(checker->current_return) &&
            !compatible(checker, checker->current_return, type, literal)){
            diag_expr(checker, TYPECHECK_TYPE_MISMATCH, stmt->as.return_statement.value, checker->current_return, type);
            return TYPECHECK_TYPE_MISMATCH;
        }
        return TYPECHECK_OK;
    }
    }
    diag_stmt(checker, TYPECHECK_INVALID_EXPRESSION, stmt, scalar_ref(NOLL_TYPE_INVALID), scalar_ref(NOLL_TYPE_INVALID));
    return TYPECHECK_INVALID_EXPRESSION;
}
TypecheckStatus typecheck_statement(const Stmt *statement, TypeDiagnostic *diagnostic){
    if (diagnostic){
        memset(diagnostic, 0, sizeof(*diagnostic));
        diagnostic->expected = invalid_ref();
        diagnostic->actual = invalid_ref();
    }
    if (!statement){
        if (diagnostic)
            diagnostic->status = TYPECHECK_INVALID_EXPRESSION;
        return TYPECHECK_INVALID_EXPRESSION;
    }
    Checker checker;
    memset(&checker, 0, sizeof(checker));
    checker.diag = diagnostic;
    checker.current_return = invalid_ref();
    if (!var_scope_enter(&checker) || !func_scope_enter(&checker)){
        if (diagnostic)
            diagnostic->status = TYPECHECK_OUT_OF_MEMORY;
        var_scope_free_chain(checker.vars);
        func_scope_free_chain(checker.funcs);
        return TYPECHECK_OUT_OF_MEMORY;
    }
    TypecheckStatus status = check_stmt(&checker, statement);
    var_scope_free_chain(checker.vars);
    func_scope_free_chain(checker.funcs);
    if (diagnostic && diagnostic->status == TYPECHECK_OK)
        diagnostic->status = status;
    return status;
}
const char *typecheck_status_string(TypecheckStatus status){
    switch (status){
    case TYPECHECK_OK: return "ok";
    case TYPECHECK_TYPE_MISMATCH: return "type mismatch";
    case TYPECHECK_UNDEFINED_VARIABLE: return "undefined variable";
    case TYPECHECK_UNDEFINED_FUNCTION: return "undefined function";
    case TYPECHECK_WRONG_ARGUMENT_COUNT: return "wrong number of arguments";
    case TYPECHECK_INVALID_RETURN: return "return outside function";
    case TYPECHECK_UNSUPPORTED_TYPE: return "type not supported by this compiler stage";
    case TYPECHECK_INVALID_EXPRESSION: return "invalid expression";
    case TYPECHECK_PRIVATE_ACCESS: return "private symbol access";
    case TYPECHECK_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid expression";
}
