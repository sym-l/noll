/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "environment.h"
static char *copy_string(const char *str){
    size_t length = strlen(str);
    char *copy = malloc(length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, str, length + 1);
    return copy;
}
static Expr *clone_expr(const Expr *expr){
    if (!expr)
        return NULL;
    Expr *copy = NULL;
    switch (expr->kind){
    case EXPR_NUMBER:
        copy = expr_number(expr->as.number.lexeme, strlen(expr->as.number.lexeme));
        break;
    case EXPR_BOOL:
        copy = expr_bool(expr->as.boolean.value);
        break;
    case EXPR_NULL:
        copy = expr_null();
        break;
    case EXPR_CHAR:
        copy = expr_char(expr->as.character.value);
        break;
    case EXPR_STRING:
        copy = expr_string(expr->as.str.bytes, expr->as.str.length);
        break;
    case EXPR_SYMBOL:
        copy = expr_symbol(expr->as.symbol.name, strlen(expr->as.symbol.name));
        break;
    case EXPR_INDEX: {
        Expr *base = clone_expr(expr->as.index.base);
        if (!base)
            return NULL;
        Expr *index = clone_expr(expr->as.index.index);
        if (!index){
            expr_free(base);
            return NULL;
        }
        copy = expr_index(base, index);
        if (!copy){
            expr_free(base);
            expr_free(index);
        }
        break;
    }
    case EXPR_FIELD: {
        Expr *base = clone_expr(expr->as.field.base);
        if (!base)
            return NULL;
        copy = expr_field(base, expr->as.field.field, strlen(expr->as.field.field));
        if (!copy)
            expr_free(base);
        break;
    }
    case EXPR_TRY: {
        Expr *operand = clone_expr(expr->as.try_expr.operand);
        if (!operand)
            return NULL;
        copy = expr_try(operand);
        if (!copy)
            expr_free(operand);
        break;
    }
    case EXPR_VARIANT_CTOR: {
        size_t count = expr->as.variant_ctor.argument_count;
        Expr **arguments = NULL;
        if (count){
            if (count > SIZE_MAX / sizeof(*arguments))
                return NULL;
            arguments = calloc(count, sizeof(*arguments));
            if (!arguments)
                return NULL;
        }
        size_t done = 0;
        while (done < count){
            arguments[done] = clone_expr(expr->as.variant_ctor.arguments[done]);
            if (!arguments[done])
                break;
            done++;
        }
        if (done < count){
            for (size_t i = 0; i < done; i++)
                expr_free(arguments[i]);
            free(arguments);
            return NULL;
        }
        copy = expr_variant_ctor(expr->as.variant_ctor.nominal_id, expr->as.variant_ctor.variant,
            strlen(expr->as.variant_ctor.variant), arguments, count);
        if (!copy){
            for (size_t i = 0; i < count; i++)
                expr_free(arguments[i]);
            free(arguments);
        }
        break;
    }
    case EXPR_MATCH: {
        Expr *scrutinee = clone_expr(expr->as.match.scrutinee);
        if (!scrutinee)
            return NULL;
        MatchArm *arms = NULL;
        if (expr->as.match.arm_count){
            if (expr->as.match.arm_count > SIZE_MAX / sizeof(*arms)){
                expr_free(scrutinee);
                return NULL;
            }
            arms = calloc(expr->as.match.arm_count, sizeof(*arms));
            if (!arms){
                expr_free(scrutinee);
                return NULL;
            }
        }
        size_t done = 0;
        int failed = 0;
        while (done < expr->as.match.arm_count && !failed){
            const MatchArm *src = &expr->as.match.arms[done];
            MatchArm *dst = &arms[done];
            dst->nominal_id = src->nominal_id;
            dst->wildcard = src->wildcard;
            if (src->variant){
                dst->variant = copy_string(src->variant);
                if (!dst->variant)
                    failed = 1;
            }
            for (size_t b = 0; b < src->binding_count && !failed; b++){
                char *binding = copy_string(src->bindings[b]);
                if (!binding){
                    failed = 1;
                    break;
                }
                char **items = realloc(dst->bindings, (dst->binding_count + 1) * sizeof(*items));
                if (!items){
                    free(binding);
                    failed = 1;
                    break;
                }
                dst->bindings = items;
                dst->bindings[dst->binding_count++] = binding;
            }
            if (!failed){
                dst->result = clone_expr(src->result);
                if (!dst->result)
                    failed = 1;
            }
            if (!failed)
                done++;
        }
        if (failed){
            Expr *bad = NULL;
            (void)bad;
            for (size_t i = 0; i <= done && i < expr->as.match.arm_count; i++){
                free(arms[i].variant);
                for (size_t b = 0; b < arms[i].binding_count; b++)
                    free(arms[i].bindings[b]);
                free(arms[i].bindings);
                expr_free(arms[i].result);
            }
            free(arms);
            expr_free(scrutinee);
            return NULL;
        }
        copy = expr_match(scrutinee, arms, expr->as.match.arm_count);
        if (!copy){
            expr_free(scrutinee);
            for (size_t i = 0; i < expr->as.match.arm_count; i++){
                free(arms[i].variant);
                for (size_t b = 0; b < arms[i].binding_count; b++)
                    free(arms[i].bindings[b]);
                free(arms[i].bindings);
                expr_free(arms[i].result);
            }
            free(arms);
        }
        break;
    }
    case EXPR_STRUCT_INIT: {
        size_t count = expr->as.struct_init.field_count;
        char **names = NULL;
        Expr **values = NULL;
        if (count){
            if (count > SIZE_MAX / sizeof(*names) || count > SIZE_MAX / sizeof(*values))
                return NULL;
            names = calloc(count, sizeof(*names));
            values = calloc(count, sizeof(*values));
            if (!names || !values){
                free(names); free(values);
                return NULL;
            }
        }
        size_t done = 0;
        while (done < count){
            names[done] = copy_string(expr->as.struct_init.field_names[done]);
            if (!names[done])
                break;
            values[done] = clone_expr(expr->as.struct_init.values[done]);
            if (!values[done])
                break;
            done++;
        }
        if (done < count){
            for (size_t i = 0; i < done; i++){
                free(names[i]);
                expr_free(values[i]);
            }
            if (done < count && names[done] && !values[done])
                free(names[done]);
            free(names);
            free(values);
            return NULL;
        }
        copy = expr_struct_init(expr->as.struct_init.nominal_id, names, values, count);
        if (!copy){
            for (size_t i = 0; i < count; i++){
                free(names[i]);
                expr_free(values[i]);
            }
            free(names);
            free(values);
        }
        break;
    }
    case EXPR_SIZEOF:
        copy = expr_type_size(expr->as.type_size.type, expr->as.type_size.mode,
            expr->as.type_size.field_name ? expr->as.type_size.field_name : "",
            expr->as.type_size.field_name ? strlen(expr->as.type_size.field_name) : 0);
        break;
    case EXPR_ARRAY_INIT: {
        size_t count = expr->as.array_init.element_count;
        Expr **elements = NULL;
        if (count){
            if (count > SIZE_MAX / sizeof(*elements))
                return NULL;
            elements = calloc(count, sizeof(*elements));
            if (!elements)
                return NULL;
        }
        size_t done = 0;
        while (done < count){
            elements[done] = clone_expr(expr->as.array_init.elements[done]);
            if (!elements[done])
                break;
            done++;
        }
        if (done < count){
            for (size_t i = 0; i < done; i++)
                expr_free(elements[i]);
            free(elements);
            return NULL;
        }
        copy = expr_array_init(elements, count);
        if (!copy){
            for (size_t i = 0; i < count; i++)
                expr_free(elements[i]);
            free(elements);
        }
        break;
    }
    case EXPR_UNARY: {
        Expr *operand = clone_expr(expr->as.unary.operand);
        if (!operand)
            return NULL;
        copy = expr_unary(expr->as.unary.op, operand);
        if (!copy)
            expr_free(operand);
        break;
    }
    case EXPR_BINARY: {
        Expr *left = clone_expr(expr->as.binary.left);
        if (!left)
            return NULL;
        Expr *right = clone_expr(expr->as.binary.right);
        if (!right){
            expr_free(left);
            return NULL;
        }
        copy = expr_binary(expr->as.binary.op, left, right);
        if (!copy){
            expr_free(left);
            expr_free(right);
        }
        break;
    }
    case EXPR_CALL: {
        size_t count = expr->as.call.argument_count;
        Expr **arguments = NULL;
        if (count){
            if (count > SIZE_MAX / sizeof(*arguments))
                return NULL;
            arguments = calloc(count, sizeof(*arguments));
            if (!arguments)
                return NULL;
        }
        for (size_t i = 0; i < count; i++){
            arguments[i] = clone_expr(expr->as.call.arguments[i]);
            if (!arguments[i]){
                for (size_t j = 0; j < i; j++)
                    expr_free(arguments[j]);
                free(arguments);
                return NULL;
            }
        }
        copy = expr_call(expr->as.call.name, strlen(expr->as.call.name), arguments, count);
        if (!copy){
            for (size_t i = 0; i < count; i++)
                expr_free(arguments[i]);
            free(arguments);
        }
        break;
    }
    }
    if (copy){
        copy->line = expr->line;
        copy->column = expr->column;
    }
    return copy;
}
static void free_parameters(char **parameters, size_t count){
    if (!parameters)
        return;
    for (size_t i = 0; i < count; i++)
        free(parameters[i]);
    free(parameters);
}
static Stmt *clone_stmt(const Stmt *stmt){
    if (!stmt)
        return NULL;
    Stmt *copy = NULL;
    switch (stmt->kind){
    case STMT_EXPRESSION: {
        Expr *expression = clone_expr(stmt->as.expression);
        if (!expression)
            return NULL;
        copy = stmt_expression(expression);
        if (!copy)
            expr_free(expression);
        break;
    }
    case STMT_LET: {
        Expr *initializer = clone_expr(stmt->as.let.initializer);
        if (!initializer)
            return NULL;
        copy = stmt_let(stmt->as.let.name, strlen(stmt->as.let.name), initializer);
        if (copy)
            copy->as.let.type = stmt->as.let.type;
        if (!copy)
            expr_free(initializer);
        break;
    }
    case STMT_EXTERN: {
        size_t count = stmt->as.function.parameter_count;
        char **parameters = NULL;
        if (count){
            if (count > SIZE_MAX / sizeof(*parameters))
                return NULL;
            parameters = calloc(count, sizeof(*parameters));
            if (!parameters)
                return NULL;
        }
        size_t done = 0;
        while (done < count){
            parameters[done] = copy_string(stmt->as.function.parameters[done]);
            if (!parameters[done])
                break;
            done++;
        }
        if (done < count){
            free_parameters(parameters, done);
            return NULL;
        }
        NollTypeRef *types = NULL;
        if (count && stmt->as.function.parameter_types){
            types = malloc(count * sizeof(*types));
            if (!types){
                free_parameters(parameters, count);
                return NULL;
            }
            memcpy(types, stmt->as.function.parameter_types, count * sizeof(*types));
        }
        copy = stmt_extern_decl(stmt->as.function.name, strlen(stmt->as.function.name), parameters, count, types, stmt->as.function.return_type);
        if (!copy){
            free_parameters(parameters, count);
            free(types);
        }
        break;
    }
    case STMT_AGGREGATE: {
        copy = stmt_aggregate_decl(stmt->as.aggregate.name, strlen(stmt->as.aggregate.name),
            stmt->as.aggregate.nominal_id, stmt->as.aggregate.is_union,
            stmt->as.aggregate.is_enum, stmt->as.aggregate.underlying);
        break;
    }
    case STMT_FUNCTION: {
        size_t count = stmt->as.function.parameter_count;
        char **parameters = NULL;
        if (count){
            if (count > SIZE_MAX / sizeof(*parameters))
                return NULL;
            parameters = calloc(count, sizeof(*parameters));
            if (!parameters)
                return NULL;
        }
        size_t done = 0;
        while (done < count){
            parameters[done] = copy_string(stmt->as.function.parameters[done]);
            if (!parameters[done])
                break;
            done++;
        }
        if (done < count){
            free_parameters(parameters, done);
            return NULL;
        }
        Stmt *body = clone_stmt(stmt->as.function.body);
        if (!body){
            free_parameters(parameters, count);
            return NULL;
        }
        copy = stmt_function(stmt->as.function.name, strlen(stmt->as.function.name), parameters, count, body);
        if (copy){
            copy->as.function.return_type = stmt->as.function.return_type;
            if (count && stmt->as.function.parameter_types){
                copy->as.function.parameter_types = malloc(count * sizeof(*copy->as.function.parameter_types));
                if (copy->as.function.parameter_types)
                    memcpy(copy->as.function.parameter_types, stmt->as.function.parameter_types, count * sizeof(*copy->as.function.parameter_types));
            }
        }
        if (!copy){
            free_parameters(parameters, count);
            stmt_free(body);
        }
        break;
    }
    case STMT_BLOCK: {
        size_t count = stmt->as.block.statement_count;
        Stmt **statements = NULL;
        if (count){
            if (count > SIZE_MAX / sizeof(*statements))
                return NULL;
            statements = calloc(count, sizeof(*statements));
            if (!statements)
                return NULL;
        }
        size_t done = 0;
        while (done < count){
            statements[done] = clone_stmt(stmt->as.block.statements[done]);
            if (!statements[done])
                break;
            done++;
        }
        if (done < count){
            for (size_t i = 0; i < done; i++)
                stmt_free(statements[i]);
            free(statements);
            return NULL;
        }
        copy = stmt_block(statements, count);
        if (!copy){
            for (size_t i = 0; i < count; i++)
                stmt_free(statements[i]);
            free(statements);
        }
        break;
    }
    case STMT_IF: {
        Expr *condition = clone_expr(stmt->as.if_statement.condition);
        if (!condition)
            return NULL;
        Stmt *then_branch = clone_stmt(stmt->as.if_statement.then_branch);
        if (!then_branch){
            expr_free(condition);
            return NULL;
        }
        Stmt *else_branch = NULL;
        if (stmt->as.if_statement.else_branch)
            else_branch = clone_stmt(stmt->as.if_statement.else_branch);
        if (stmt->as.if_statement.else_branch && !else_branch){
            expr_free(condition);
            stmt_free(then_branch);
            return NULL;
        }
        copy = stmt_if(condition, then_branch, else_branch);
        if (!copy){
            expr_free(condition);
            stmt_free(then_branch);
            stmt_free(else_branch);
        }
        break;
    }
    case STMT_ASSIGN_DEREF: {
        Expr *pointer = clone_expr(stmt->as.assign_deref.pointer);
        if (!pointer)
            return NULL;
        Expr *value = clone_expr(stmt->as.assign_deref.value);
        if (!value){
            expr_free(pointer);
            return NULL;
        }
        copy = stmt_assign_deref(pointer, value);
        if (!copy){
            expr_free(pointer);
            expr_free(value);
        }
        break;
    }
    case STMT_ASSIGN_INDEX: {
        Expr *base = clone_expr(stmt->as.assign_index.base);
        if (!base)
            return NULL;
        Expr *index = clone_expr(stmt->as.assign_index.index);
        if (!index){
            expr_free(base);
            return NULL;
        }
        Expr *value = clone_expr(stmt->as.assign_index.value);
        if (!value){
            expr_free(base);
            expr_free(index);
            return NULL;
        }
        copy = stmt_assign_index(base, index, value);
        if (!copy){
            expr_free(base);
            expr_free(index);
            expr_free(value);
        }
        break;
    }
    case STMT_ASSIGN_FIELD: {
        Expr *base = clone_expr(stmt->as.assign_field.base);
        if (!base)
            return NULL;
        Expr *value = clone_expr(stmt->as.assign_field.value);
        if (!value){
            expr_free(base);
            return NULL;
        }
        copy = stmt_assign_field(base, stmt->as.assign_field.field, strlen(stmt->as.assign_field.field), value);
        if (!copy){
            expr_free(base);
            expr_free(value);
        }
        break;
    }
    case STMT_ASSIGN: {
        Expr *value = clone_expr(stmt->as.assign.value);
        if (!value)
            return NULL;
        copy = stmt_assign(stmt->as.assign.name, strlen(stmt->as.assign.name), value);
        if (!copy)
            expr_free(value);
        break;
    }
    case STMT_WHILE: {
        Expr *condition = clone_expr(stmt->as.while_statement.condition);
        if (!condition)
            return NULL;
        Stmt *body = clone_stmt(stmt->as.while_statement.body);
        if (!body){
            expr_free(condition);
            return NULL;
        }
        copy = stmt_while(condition, body);
        if (!copy){
            expr_free(condition);
            stmt_free(body);
        }
        break;
    }
    case STMT_FOR: {
        Stmt *init = NULL;
        Expr *condition = NULL;
        Stmt *step = NULL;
        if (stmt->as.for_statement.init){
            init = clone_stmt(stmt->as.for_statement.init);
            if (!init)
                return NULL;
        }
        if (stmt->as.for_statement.condition){
            condition = clone_expr(stmt->as.for_statement.condition);
            if (!condition){
                stmt_free(init);
                return NULL;
            }
        }
        if (stmt->as.for_statement.step){
            step = clone_stmt(stmt->as.for_statement.step);
            if (!step){
                stmt_free(init);
                expr_free(condition);
                return NULL;
            }
        }
        Stmt *body = clone_stmt(stmt->as.for_statement.body);
        if (!body){
            stmt_free(init);
            expr_free(condition);
            stmt_free(step);
            return NULL;
        }
        copy = stmt_for(init, condition, step, body);
        if (!copy){
            stmt_free(init);
            expr_free(condition);
            stmt_free(step);
            stmt_free(body);
        }
        break;
    }
    case STMT_BREAK:
        copy = stmt_break();
        break;
    case STMT_CONTINUE:
        copy = stmt_continue();
        break;
    case STMT_DEFER: {
        Stmt *inner = clone_stmt(stmt->as.defer_stmt.stmt);
        if (!inner)
            return NULL;
        copy = stmt_defer(inner);
        if (!copy)
            stmt_free(inner);
        break;
    }
    case STMT_RETURN: {
        Expr *value = NULL;
        if (stmt->as.return_statement.value){
            value = clone_expr(stmt->as.return_statement.value);
            if (!value)
                return NULL;
        }
        copy = stmt_return(value);
        if (!copy)
            expr_free(value);
        break;
    }
    }
    return copy;
}
static void function_entry_free(FunctionEntry *function){
    free(function->name);
    for (size_t i = 0; i < function->parameter_count; i++)
        free(function->parameters[i]);
    free(function->parameters);
    free(function->parameter_types);
    stmt_free(function->body);
    memset(function, 0, sizeof(*function));
}
static EnvMemory *env_memory_new(void){
    EnvMemory *memory = malloc(sizeof(*memory));
    if (!memory)
        return NULL;
    memory->size = 65536;
    memory->used = 16;
    memory->bytes = calloc(memory->size, 1);
    if (!memory->bytes){
        free(memory);
        return NULL;
    }
    return memory;
}
static int env_memory_ensure(Environment *env){
    if (!env)
        return 0;
    if (!env->memory)
        env->memory = env_memory_new();
    return env->memory != NULL;
}
static void env_memory_free(EnvMemory *memory){
    if (!memory)
        return;
    free(memory->bytes);
    free(memory);
}
void environment_init(Environment *env){
    env->entries = NULL;
    env->count = 0;
    env->capacity = 0;
    env->functions = NULL;
    env->function_count = 0;
    env->function_capacity = 0;
    env->parent = NULL;
    env->memory = env_memory_new();
    env->next_function_serial = 0;
}
void environment_init_scope(Environment *env, const Environment *parent){
    environment_init(env);
    env->parent = parent;
    if (parent && parent->memory){
        env_memory_free(env->memory);
        env->memory = parent->memory;
    }
}
size_t environment_alloc_bytes(Environment *env, size_t size){
    if (!env_memory_ensure(env))
        return 0;
    EnvMemory *memory = env->memory;
    size_t aligned = (memory->used + 7) & ~(size_t)7;
    if (size > memory->size || aligned > memory->size - size){
        size_t needed = aligned + size;
        size_t next_size = memory->size;
        while (next_size < needed){
            if (next_size > SIZE_MAX / 2)
                return 0;
            next_size *= 2;
        }
        unsigned char *next = realloc(memory->bytes, next_size);
        if (!next)
            return 0;
        memset(next + memory->size, 0, next_size - memory->size);
        memory->bytes = next;
        memory->size = next_size;
    }
    memory->used = aligned + size;
    return aligned;
}
int environment_mem_write(Environment *env, size_t address, const void *source, size_t size){
    if (!env || !source || !address || !env_memory_ensure(env))
        return 0;
    EnvMemory *memory = env->memory;
    if (address > memory->used || size > memory->used - address)
        return 0;
    memcpy(memory->bytes + address, source, size);
    return 1;
}
int environment_mem_read(Environment *env, size_t address, void *dest, size_t size){
    if (!env || !dest || !address || !env_memory_ensure(env))
        return 0;
    EnvMemory *memory = env->memory;
    if (address > memory->used || size > memory->used - address)
        return 0;
    memcpy(dest, memory->bytes + address, size);
    return 1;
}
static void entry_write_bytes(Environment *env, EnvEntry *entry){
    if (!entry->has_address || entry->array_length)
        return;
    if (entry->is_ptr || entry->ptr_kind > 0 || entry->is_int || entry->is_bool){
        int64_t stored = entry->is_bool && entry->ptr_kind == 0 ? (entry->ivalue ? 1 : 0) : entry->ivalue;
        environment_mem_write(env, entry->address, &stored, sizeof(stored));
    } else {
        environment_mem_write(env, entry->address, &entry->value, sizeof(entry->value));
    }
}
static int entry_ensure_address(Environment *env, EnvEntry *entry){
    if (entry->has_address)
        return 1;
    size_t size = entry->array_length ? entry->array_length * 8 : 8;
    size_t address = environment_alloc_bytes(env, size);
    if (!address)
        return 0;
    entry->address = address;
    entry->has_address = 1;
    return 1;
}
void environment_free(Environment *env){
    if (!env)
        return;
    if (!env->parent){
        env_memory_free(env->memory);
        env->memory = NULL;
    }
    for (size_t i = 0; i < env->count; i++)
        free(env->entries[i].name);
    free(env->entries);
    for (size_t i = 0; i < env->function_count; i++)
        function_entry_free(&env->functions[i]);
    free(env->functions);
    /* Reset without allocating a fresh memory registry: a freed
     * stack environment is discarded, and allocation here would
     * leak a registry nobody will ever free. */
    env->entries = NULL;
    env->count = 0;
    env->capacity = 0;
    env->functions = NULL;
    env->function_count = 0;
    env->function_capacity = 0;
    env->parent = NULL;
    env->memory = NULL;
}
int environment_set(Environment *env, const char *name, double value){
    if (!env || !name)
        return 0;
    for (size_t i = 0; i < env->count; i++){
        if (strcmp(env->entries[i].name, name) == 0){
            env->entries[i].value = value;
            env->entries[i].is_int = 0;
            env->entries[i].is_bool = 0;
            env->entries[i].ptr_kind = 0;
            env->entries[i].is_ptr = 0;
            env->entries[i].array_length = 0;
            env->entries[i].elem_kind = 0;
            entry_ensure_address(env, &env->entries[i]);
            entry_write_bytes(env, &env->entries[i]);
            return 1;
        }
    }
    char *copy = copy_string(name);
    if (!copy)
        return 0;
    if (env->count == env->capacity){
        size_t capacity = env->capacity ? env->capacity * 2 : 8;
        if (capacity < env->capacity || capacity > SIZE_MAX / sizeof(*env->entries)){
            free(copy);
            return 0;
        }
        EnvEntry *entries = realloc(env->entries, capacity * sizeof(*entries));
        if (!entries){
            free(copy);
            return 0;
        }
        env->entries = entries;
        env->capacity = capacity;
    }
    env->entries[env->count].name = copy;
    env->entries[env->count].value = value;
    env->entries[env->count].ivalue = 0;
    env->entries[env->count].is_int = 0;
    env->entries[env->count].is_bool = 0;
    env->entries[env->count].ptr_kind = 0;
    env->entries[env->count].is_ptr = 0;
    env->entries[env->count].array_length = 0;
    env->entries[env->count].elem_kind = 0;
    env->entries[env->count].has_address = 0;
    env->entries[env->count].address = 0;
    env->entries[env->count].nominal_id = -1;
    entry_ensure_address(env, &env->entries[env->count]);
    entry_write_bytes(env, &env->entries[env->count]);
    env->count++;
    return 1;
}
static EnvEntry *find_entry_in_scope(Environment *env, const char *name){
    if (!env)
        return NULL;
    for (size_t i = 0; i < env->count; i++){
        if (strcmp(env->entries[i].name, name) == 0)
            return &env->entries[i];
    }
    return NULL;
}
static EnvEntry *find_entry(Environment *env, const char *name, Environment **owner_out){
    for (Environment *scope = env; scope; scope = (Environment *)scope->parent){
        EnvEntry *entry = find_entry_in_scope(scope, name);
        if (entry){
            if (owner_out)
                *owner_out = scope;
            return entry;
        }
    }
    return NULL;
}
static EnvEntry *create_entry(Environment *env, const char *name){
    char *copy = copy_string(name);
    if (!copy)
        return NULL;
    if (env->count == env->capacity){
        size_t capacity = env->capacity ? env->capacity * 2 : 8;
        if (capacity < env->capacity || capacity > SIZE_MAX / sizeof(*env->entries)){
            free(copy);
            return NULL;
        }
        EnvEntry *entries = realloc(env->entries, capacity * sizeof(*entries));
        if (!entries){
            free(copy);
            return NULL;
        }
        env->entries = entries;
        env->capacity = capacity;
    }
    EnvEntry *entry = &env->entries[env->count++];
    memset(entry, 0, sizeof(*entry));
    entry->nominal_id = -1;
    entry->name = copy;
    return entry;
}
int environment_assign(Environment *env, const char *name, double value){
    Environment *owner = NULL;
    EnvEntry *entry = find_entry(env, name, &owner);
    if (!entry)
        return 0;
    entry->value = value;
    entry->is_int = 0;
    entry->is_bool = 0;
    entry->ptr_kind = 0;
    entry->is_ptr = 0;
    entry_write_bytes(owner, entry);
    return 1;
}
int environment_get(const Environment *env, const char *name, double *value){
    if (!env || !name || !value)
        return 0;
    for (const Environment *scope = env; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->entries[i].name, name) == 0){
                const EnvEntry *entry = &scope->entries[i];
                if (entry->has_address && entry->array_length == 0 && scope->memory && scope->memory->bytes){
                    if (entry->is_ptr || entry->ptr_kind > 0 || entry->is_int || entry->is_bool){
                        int64_t stored = entry->ivalue;
                        if (entry->address + sizeof(stored) <= scope->memory->used)
                            memcpy(&stored, scope->memory->bytes + entry->address, sizeof(stored));
                        *value = entry->is_ptr ? (double)stored : entry->is_bool ? (stored ? 1.0 : 0.0) : (double)stored;
                    } else {
                        double stored = entry->value;
                        if (entry->address + sizeof(stored) <= scope->memory->used)
                            memcpy(&stored, scope->memory->bytes + entry->address, sizeof(stored));
                        *value = stored;
                    }
                    return 1;
                }
                *value = entry->value;
                return 1;
            }
        }
    }
    return 0;
}
int environment_set_int(Environment *env, const char *name, int64_t value){
    EnvEntry *entry = find_entry_in_scope(env, name);
    if (!entry)
        entry = create_entry(env, name);
    if (!entry)
        return 0;
    entry->ivalue = value;
    entry->value = (double)value;
    entry->is_int = 1;
    entry->is_bool = 0;
    entry->ptr_kind = 0;
    entry->is_ptr = 0;
    entry->array_length = 0;
    entry_ensure_address(env, entry);
    entry_write_bytes(env, entry);
    return 1;
}
int environment_assign_int(Environment *env, const char *name, int64_t value){
    Environment *owner = NULL;
    EnvEntry *entry = find_entry(env, name, &owner);
    if (!entry)
        return 0;
    entry->ivalue = value;
    entry->value = (double)value;
    entry->is_int = 1;
    entry->is_bool = 0;
    entry->ptr_kind = 0;
    entry->is_ptr = 0;
    entry_write_bytes(owner, entry);
    return 1;
}
int environment_set_bool(Environment *env, const char *name, int value){
    EnvEntry *entry = find_entry_in_scope(env, name);
    if (!entry)
        entry = create_entry(env, name);
    if (!entry)
        return 0;
    entry->ivalue = value ? 1 : 0;
    entry->value = value ? 1.0 : 0.0;
    entry->is_int = 0;
    entry->is_bool = 1;
    entry->ptr_kind = 0;
    entry->is_ptr = 0;
    entry->array_length = 0;
    entry_ensure_address(env, entry);
    entry_write_bytes(env, entry);
    return 1;
}
int environment_assign_bool(Environment *env, const char *name, int value){
    Environment *owner = NULL;
    EnvEntry *entry = find_entry(env, name, &owner);
    if (!entry)
        return 0;
    entry->ivalue = value ? 1 : 0;
    entry->value = value ? 1.0 : 0.0;
    entry->is_int = 0;
    entry->is_bool = 1;
    entry->ptr_kind = 0;
    entry->is_ptr = 0;
    entry_write_bytes(owner, entry);
    return 1;
}
int environment_set_ptr(Environment *env, const char *name, size_t address, int pointee_kind){
    EnvEntry *entry = find_entry_in_scope(env, name);
    if (!entry)
        entry = create_entry(env, name);
    if (!entry)
        return 0;
    entry->ivalue = (int64_t)address;
    entry->value = (double)address;
    entry->is_int = 0;
    entry->is_bool = 0;
    entry->ptr_kind = pointee_kind;
    entry->is_ptr = 1;
    entry->array_length = 0;
    entry_ensure_address(env, entry);
    entry_write_bytes(env, entry);
    return 1;
}
int environment_assign_ptr(Environment *env, const char *name, size_t address){
    Environment *owner = NULL;
    EnvEntry *entry = find_entry(env, name, &owner);
    if (!entry)
        return 0;
    entry->ivalue = (int64_t)address;
    entry->value = (double)address;
    entry_write_bytes(owner, entry);
    return 1;
}
int environment_set_array(Environment *env, const char *name, int elem_kind, size_t length){
    EnvEntry *entry = find_entry_in_scope(env, name);
    if (entry && entry->has_address && entry->array_length == length && entry->elem_kind == elem_kind){
        memset(env->memory->bytes + entry->address, 0, length * 8);
        return 1;
    }
    if (!entry)
        entry = create_entry(env, name);
    if (!entry)
        return 0;
    entry->is_int = 0;
    entry->is_bool = 0;
    entry->ptr_kind = 0;
    entry->array_length = length;
    entry->elem_kind = elem_kind;
    entry->has_address = 0;
    entry->address = 0;
    if (!entry_ensure_address(env, entry))
        return 0;
    memset(env->memory->bytes + entry->address, 0, length * 8);
    return 1;
}
int environment_entry_info(const Environment *env, const char *name, int *kind, int *ptr_kind, size_t *array_length, size_t *address, int *elem_kind){
    if (!env || !name)
        return -1;
    for (const Environment *scope = env; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->entries[i].name, name) == 0){
                const EnvEntry *entry = &scope->entries[i];
                if (kind)
                    *kind = entry->is_ptr ? 3 : entry->is_int ? 1 : entry->is_bool ? 2 : 0;
                if (ptr_kind)
                    *ptr_kind = entry->ptr_kind;
                if (array_length)
                    *array_length = entry->array_length;
                if (address)
                    *address = entry->address;
                if (elem_kind)
                    *elem_kind = entry->elem_kind;
                return entry->has_address ? 1 : 0;
            }
        }
    }
    return -1;
}
int environment_get_int_value(const Environment *env, const char *name, int64_t *out){
    if (!env || !name || !out)
        return 0;
    for (const Environment *scope = env; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->entries[i].name, name) == 0){
                if (!scope->entries[i].is_int)
                    return 0;
                *out = scope->entries[i].ivalue;
                /* Pointer writes update the addressed bytes but
                 * not ivalue; prefer current memory contents when
                 * the entry is addressed. */
                if (scope->entries[i].has_address && !scope->entries[i].array_length){
                    int64_t stored = 0;
                    if (environment_mem_read((Environment *)env, scope->entries[i].address, &stored, sizeof(stored)))
                        *out = stored;
                }
                return 1;
            }
        }
    }
    return 0;
}
int environment_is_int_var(const Environment *env, const char *name){
    if (!env || !name)
        return -1;
    for (const Environment *scope = env; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->entries[i].name, name) == 0)
                return scope->entries[i].is_int ? 1 : 0;
        }
    }
    return -1;
}
int environment_is_bool_var(const Environment *env, const char *name){
    if (!env || !name)
        return -1;
    for (const Environment *scope = env; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->entries[i].name, name) == 0)
                return scope->entries[i].is_bool ? 1 : 0;
        }
    }
    return -1;
}
int environment_set_object(Environment *env, const char *name, int nominal_id, size_t units){
    EnvEntry *entry = find_entry_in_scope(env, name);
    if (!entry)
        entry = create_entry(env, name);
    if (!entry)
        return 0;
    entry->is_int = 0;
    entry->is_bool = 0;
    entry->ptr_kind = 0;
    entry->is_ptr = 0;
    entry->nominal_id = nominal_id;
    if (entry->has_address && entry->array_length == units && entry->elem_kind == 1){
        if (env->memory && env->memory->bytes)
            memset(env->memory->bytes + entry->address, 0, units * 8);
        return 1;
    }
    entry->array_length = units;
    entry->elem_kind = 1;
    entry->has_address = 0;
    entry->address = 0;
    if (!entry_ensure_address(env, entry))
        return 0;
    if (env->memory && env->memory->bytes)
        memset(env->memory->bytes + entry->address, 0, units * 8);
    return 1;
}
int environment_set_ptr_nominal(Environment *env, const char *name, size_t address, int pointee_kind, int pointee_nominal){
    if (!environment_set_ptr(env, name, address, pointee_kind))
        return 0;
    EnvEntry *entry = find_entry_in_scope(env, name);
    if (entry)
        entry->nominal_id = pointee_nominal;
    return 1;
}
int environment_entry_nominal(const Environment *env, const char *name){
    if (!env || !name)
        return -1;
    for (const Environment *scope = env; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->entries[i].name, name) == 0)
                return scope->entries[i].nominal_id;
        }
    }
    return -1;
}
int environment_set_function_typed(Environment *env, const char *name, char *const *parameters, const NollTypeRef *parameter_types, size_t parameter_count, NollTypeRef return_type, const Stmt *body){
    int ok = environment_set_function(env, name, parameters, parameter_count, body);
    if (!ok)
        return 0;
    /* Re-attach the annotations lost by the untyped registration:
     * find the just-stored entry and copy the types onto it. */
    for (size_t i = 0; i < env->function_count; i++){
        if (strcmp(env->functions[i].name, name) != 0)
            continue;
        FunctionEntry *entry = &env->functions[i];
        entry->return_type = return_type;
        free(entry->parameter_types);
        entry->parameter_types = NULL;
        if (parameter_count && parameter_types){
            entry->parameter_types = malloc(parameter_count * sizeof(*entry->parameter_types));
            if (!entry->parameter_types)
                return 0;
            memcpy(entry->parameter_types, parameter_types, parameter_count * sizeof(*entry->parameter_types));
        }
        return 1;
    }
    return 0;
}
int environment_set_function(Environment *env, const char *name, char *const *parameters, size_t parameter_count, const Stmt *body){
    if (!env || !name || !body || (parameter_count && !parameters))
        return 0;
    FunctionEntry function = {0};
    function.name = copy_string(name);
    if (!function.name)
        return 0;
    if (parameter_count){
        if (parameter_count > SIZE_MAX / sizeof(*function.parameters))
            goto fail;
        function.parameters = calloc(parameter_count, sizeof(*function.parameters));
        if (!function.parameters)
            goto fail;
    }
    for (size_t i = 0; i < parameter_count; i++){
        function.parameters[i] = copy_string(parameters[i]);
        if (!function.parameters[i])
            goto fail;
        function.parameter_count++;
    }
    function.body = clone_stmt(body);
    if (!function.body)
        goto fail;
    function.closure = env;
    {
        Environment *root = env;
        while (root->parent)
            root = (Environment *)root->parent;
        function.serial_id = root->next_function_serial++;
    }
    for (size_t i = 0; i < env->function_count; i++){
        if (strcmp(env->functions[i].name, name) == 0){
            function_entry_free(&env->functions[i]);
            env->functions[i] = function;
            return 1;
        }
    }
    if (env->function_count == env->function_capacity){
        size_t capacity = env->function_capacity ? env->function_capacity * 2 : 8;
        if (capacity < env->function_capacity || capacity > SIZE_MAX / sizeof(*env->functions))
            goto fail;
        FunctionEntry *items = realloc(env->functions, capacity * sizeof(*items));
        if (!items)
            goto fail;
        env->functions = items;
        env->function_capacity = capacity;
    }
    env->functions[env->function_count++] = function;
    return 1;
fail:
    function_entry_free(&function);
    return 0;
}
const FunctionEntry *environment_get_function_by_serial(const Environment *env, int serial_id){
    if (!env || serial_id < 0)
        return NULL;
    for (const Environment *scope = env; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->function_count; i++){
            if (scope->functions[i].serial_id == serial_id)
                return &scope->functions[i];
        }
    }
    return NULL;
}
int environment_function_value(const Environment *env, const char *name, double *value_out){
    const FunctionEntry *function = environment_get_function(env, name);
    if (!function || !value_out)
        return 0;
    *value_out = function->is_extern ? -(double)(function->serial_id + 1) : (double)(function->serial_id + 1);
    return 1;
}
int environment_set_extern_function(Environment *env, const char *name, char *const *parameters, const NollTypeRef *parameter_types, size_t parameter_count, NollTypeRef return_type){
    if (!env || !name || (parameter_count && !parameters))
        return 0;
    FunctionEntry function = {0};
    function.name = copy_string(name);
    if (!function.name)
        return 0;
    function.is_extern = 1;
    {
        Environment *root = env;
        while (root->parent)
            root = (Environment *)root->parent;
        function.serial_id = root->next_function_serial++;
    }
    if (parameter_count){
        if (parameter_count > SIZE_MAX / sizeof(*function.parameters)){
            free(function.name);
            return 0;
        }
        function.parameters = calloc(parameter_count, sizeof(*function.parameters));
        function.parameter_types = malloc(parameter_count * sizeof(*function.parameter_types));
        if (!function.parameters || !function.parameter_types){
            free(function.parameters);
            free(function.parameter_types);
            free(function.name);
            return 0;
        }
        for (size_t i = 0; i < parameter_count; i++){
            function.parameters[i] = copy_string(parameters[i]);
            if (!function.parameters[i]){
                function.parameter_count = i;
                function_entry_free(&function);
                return 0;
            }
            function.parameter_types[i] = parameter_types ? parameter_types[i] : noll_type_ref_scalar(NOLL_TYPE_INVALID);
        }
        function.parameter_count = parameter_count;
    }
    function.return_type = return_type;
    function.closure = env;
    for (size_t i = 0; i < env->function_count; i++){
        if (strcmp(env->functions[i].name, name) == 0){
            function_entry_free(&env->functions[i]);
            env->functions[i] = function;
            return 1;
        }
    }
    if (env->function_count == env->function_capacity){
        size_t capacity = env->function_capacity ? env->function_capacity * 2 : 8;
        if (capacity < env->function_capacity || capacity > SIZE_MAX / sizeof(*env->functions)){
            function_entry_free(&function);
            return 0;
        }
        FunctionEntry *items = realloc(env->functions, capacity * sizeof(*items));
        if (!items){
            function_entry_free(&function);
            return 0;
        }
        env->functions = items;
        env->function_capacity = capacity;
    }
    env->functions[env->function_count++] = function;
    return 1;
}
const FunctionEntry *environment_get_function(const Environment *env, const char *name){
    if (!env || !name)
        return NULL;
    for (const Environment *scope = env; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->function_count; i++){
            if (strcmp(scope->functions[i].name, name) == 0)
                return &scope->functions[i];
        }
    }
    return NULL;
}
