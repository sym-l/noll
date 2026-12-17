/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdlib.h>
#include <string.h>
#include "ast.h"
#include <stdint.h>
static char *copy_string(const char *src, size_t length){
    char *str = malloc(length + 1);
    if (!str)
        return NULL;
    memcpy(str, src, length);
    str[length] = '\0';
    return str;
}
Expr *expr_number(const char *lexeme, size_t length){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->as.number.lexeme = copy_string(lexeme, length);
    if (!expr->as.number.lexeme){
        free(expr);
        return NULL;
    }
    expr->kind = EXPR_NUMBER;
    return expr;
}
int noll_int_literal_is_integer(const char *lexeme){
    if (!lexeme || !*lexeme)
        return 0;
    for (const char *p = lexeme; *p; p++){
        if (*p < '0' || *p > '9')
            return 0;
    }
    return 1;
}
int64_t noll_parse_int_literal_bits(const char *lexeme){
    uint64_t magnitude = 0;
    if (!lexeme)
        return 0;
    /* Manual accumulation: overflow wraps modulo 2^64 (the
     * language's defined wrap semantics) with no UB and no
     * floating-point precision loss. */
    if (!noll_int_literal_is_integer(lexeme))
        return 0;
    for (const char *p = lexeme; *p; p++)
        magnitude = magnitude * 10u + (uint64_t)(*p - '0');
    int64_t bits;
    memcpy(&bits, &magnitude, sizeof(bits));
    return bits;
}
Expr *expr_bool(int value){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_BOOL;
    expr->as.boolean.value = value ? 1 : 0;
    return expr;
}
Expr *expr_symbol(const char *name, size_t length){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->as.symbol.name = copy_string(name, length);
    if (!expr->as.symbol.name){
        free(expr);
        return NULL;
    }
    expr->kind = EXPR_SYMBOL;
    return expr;
}
Expr *expr_null(void){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_NULL;
    return expr;
}
Expr *expr_char(unsigned char value){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_CHAR;
    expr->as.character.value = value;
    return expr;
}
Expr *expr_string(const char *bytes, size_t length){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_STRING;
    expr->as.str.bytes = malloc(length ? length : 1);
    if (!expr->as.str.bytes){
        free(expr);
        return NULL;
    }
    if (length)
        memcpy(expr->as.str.bytes, bytes, length);
    expr->as.str.length = length;
    return expr;
}
Expr *expr_variant_ctor(int nominal_id, const char *variant, size_t variant_length, Expr **arguments, size_t argument_count){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_VARIANT_CTOR;
    expr->as.variant_ctor.nominal_id = nominal_id;
    expr->as.variant_ctor.variant = copy_string(variant, variant_length);
    if (!expr->as.variant_ctor.variant){
        free(expr);
        return NULL;
    }
    expr->as.variant_ctor.arguments = arguments;
    expr->as.variant_ctor.argument_count = argument_count;
    return expr;
}
Expr *expr_match(Expr *scrutinee, MatchArm *arms, size_t arm_count){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_MATCH;
    expr->as.match.scrutinee = scrutinee;
    expr->as.match.arms = arms;
    expr->as.match.arm_count = arm_count;
    return expr;
}
Expr *expr_try(Expr *operand){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_TRY;
    expr->as.try_expr.operand = operand;
    return expr;
}
Expr *expr_index(Expr *base, Expr *index){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_INDEX;
    expr->as.index.base = base;
    expr->as.index.index = index;
    return expr;
}
Expr *expr_array_init(Expr **elements, size_t element_count){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_ARRAY_INIT;
    expr->as.array_init.elements = elements;
    expr->as.array_init.element_count = element_count;
    return expr;
}
Expr *expr_field(Expr *base, const char *field, size_t field_length){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_FIELD;
    expr->as.field.base = base;
    expr->as.field.field = copy_string(field, field_length);
    if (!expr->as.field.field){
        free(expr);
        return NULL;
    }
    return expr;
}
Expr *expr_struct_init(int nominal_id, char **field_names, Expr **values, size_t field_count){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_STRUCT_INIT;
    expr->as.struct_init.nominal_id = nominal_id;
    expr->as.struct_init.field_names = field_names;
    expr->as.struct_init.values = values;
    expr->as.struct_init.field_count = field_count;
    return expr;
}
Expr *expr_type_size(NollTypeRef type, int mode, const char *field_name, size_t field_length){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_SIZEOF;
    expr->as.type_size.type = type;
    expr->as.type_size.mode = mode;
    expr->as.type_size.field_name = field_name ? copy_string(field_name, field_length) : NULL;
    if (field_name && !expr->as.type_size.field_name){
        free(expr);
        return NULL;
    }
    return expr;
}
Expr *expr_unary(UnaryOp op, Expr *operand){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_UNARY;
    expr->as.unary.op = op;
    expr->as.unary.operand = operand;
    return expr;
}
Expr *expr_binary(BinaryOp op, Expr *left, Expr *right){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->kind = EXPR_BINARY;
    expr->as.binary.op = op;
    expr->as.binary.left = left;
    expr->as.binary.right = right;
    return expr;
}
Expr *expr_call(const char *name, size_t length, Expr **arguments, size_t argument_count){
    Expr *expr = calloc(1, sizeof(*expr));
    if (!expr)
        return NULL;
    expr->as.call.name = copy_string(name, length);
    if (!expr->as.call.name){
        free(expr);
        return NULL;
    }
    expr->kind = EXPR_CALL;
    expr->as.call.arguments = arguments;
    expr->as.call.argument_count = argument_count;
    return expr;
}
void expr_free(Expr *expr){
    if (!expr)
        return;
    switch (expr->kind){
    case EXPR_NUMBER:
        free(expr->as.number.lexeme);
        break;
    case EXPR_BOOL:
        break;
    case EXPR_CHAR:
        break;
    case EXPR_STRING:
        free(expr->as.str.bytes);
        break;
    case EXPR_TRY:
        expr_free(expr->as.try_expr.operand);
        break;
    case EXPR_VARIANT_CTOR:
        free(expr->as.variant_ctor.variant);
        for (size_t i = 0; i < expr->as.variant_ctor.argument_count; i++)
            expr_free(expr->as.variant_ctor.arguments[i]);
        free(expr->as.variant_ctor.arguments);
        break;
    case EXPR_MATCH:
        expr_free(expr->as.match.scrutinee);
        for (size_t i = 0; i < expr->as.match.arm_count; i++){
            free(expr->as.match.arms[i].variant);
            for (size_t b = 0; b < expr->as.match.arms[i].binding_count; b++)
                free(expr->as.match.arms[i].bindings[b]);
            free(expr->as.match.arms[i].bindings);
            expr_free(expr->as.match.arms[i].result);
        }
        free(expr->as.match.arms);
        break;
    case EXPR_NULL:
        break;
    case EXPR_INDEX:
        expr_free(expr->as.index.base);
        expr_free(expr->as.index.index);
        break;
    case EXPR_FIELD:
        expr_free(expr->as.field.base);
        free(expr->as.field.field);
        break;
    case EXPR_STRUCT_INIT:
        for (size_t i = 0; i < expr->as.struct_init.field_count; i++){
            free(expr->as.struct_init.field_names[i]);
            expr_free(expr->as.struct_init.values[i]);
        }
        free(expr->as.struct_init.field_names);
        free(expr->as.struct_init.values);
        break;
    case EXPR_SIZEOF:
        free(expr->as.type_size.field_name);
        break;
    case EXPR_ARRAY_INIT:
        for (size_t i = 0; i < expr->as.array_init.element_count; i++)
            expr_free(expr->as.array_init.elements[i]);
        free(expr->as.array_init.elements);
        break;
    case EXPR_SYMBOL:
        free(expr->as.symbol.name);
        break;
    case EXPR_UNARY:
        expr_free(expr->as.unary.operand);
        break;
    case EXPR_BINARY:
        expr_free(expr->as.binary.left);
        expr_free(expr->as.binary.right);
        break;
    case EXPR_CALL:
        free(expr->as.call.name);
        for (size_t i = 0; i < expr->as.call.argument_count; i++)
            expr_free(expr->as.call.arguments[i]);
        free(expr->as.call.arguments);
        break;
    }
    free(expr);
}
Stmt *stmt_expression(Expr *expression){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_EXPRESSION;
    stmt->as.expression = expression;
    return stmt;
}
Stmt *stmt_let(const char *name, size_t length, Expr *initializer){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->as.let.name = copy_string(name, length);
    if (!stmt->as.let.name){
        free(stmt);
        return NULL;
    }
    stmt->kind = STMT_LET;
    stmt->as.let.initializer = initializer;
    stmt->as.let.type = noll_type_ref_scalar(NOLL_TYPE_INVALID);
    return stmt;
}
Stmt *stmt_function(const char *name, size_t length, char **parameters, size_t parameter_count, Stmt *body){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->as.function.name = copy_string(name, length);
    if (!stmt->as.function.name){
        free(stmt);
        return NULL;
    }
    stmt->kind = STMT_FUNCTION;
    stmt->as.function.parameters = parameters;
    stmt->as.function.parameter_count = parameter_count;
    stmt->as.function.parameter_types = NULL;
    stmt->as.function.return_type = noll_type_ref_scalar(NOLL_TYPE_INVALID);
    stmt->as.function.body = body;
    return stmt;
}
Stmt *stmt_extern_decl(const char *name, size_t length, char **parameters, size_t parameter_count, NollTypeRef *parameter_types, NollTypeRef return_type){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->as.function.name = copy_string(name, length);
    if (!stmt->as.function.name){
        free(stmt);
        return NULL;
    }
    stmt->kind = STMT_EXTERN;
    stmt->as.function.parameters = parameters;
    stmt->as.function.parameter_count = parameter_count;
    stmt->as.function.parameter_types = parameter_types;
    stmt->as.function.return_type = return_type;
    stmt->as.function.body = NULL;
    return stmt;
}
Stmt *stmt_block(Stmt **statements, size_t statement_count){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_BLOCK;
    stmt->as.block.statements = statements;
    stmt->as.block.statement_count = statement_count;
    return stmt;
}
Stmt *stmt_if(Expr *condition, Stmt *then_branch, Stmt *else_branch){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_IF;
    stmt->as.if_statement.condition = condition;
    stmt->as.if_statement.then_branch = then_branch;
    stmt->as.if_statement.else_branch = else_branch;
    return stmt;
}
Stmt *stmt_assign(const char *name, size_t length, Expr *value){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->as.assign.name = copy_string(name, length);
    if (!stmt->as.assign.name){
        free(stmt);
        return NULL;
    }
    stmt->kind = STMT_ASSIGN;
    stmt->as.assign.value = value;
    return stmt;
}
Stmt *stmt_assign_deref(Expr *pointer, Expr *value){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_ASSIGN_DEREF;
    stmt->as.assign_deref.pointer = pointer;
    stmt->as.assign_deref.value = value;
    return stmt;
}
Stmt *stmt_assign_index(Expr *base, Expr *index, Expr *value){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_ASSIGN_INDEX;
    stmt->as.assign_index.base = base;
    stmt->as.assign_index.index = index;
    stmt->as.assign_index.value = value;
    return stmt;
}
Stmt *stmt_assign_field(Expr *base, const char *field, size_t field_length, Expr *value){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_ASSIGN_FIELD;
    stmt->as.assign_field.base = base;
    stmt->as.assign_field.field = copy_string(field, field_length);
    if (!stmt->as.assign_field.field){
        free(stmt);
        return NULL;
    }
    stmt->as.assign_field.value = value;
    return stmt;
}
Stmt *stmt_aggregate_decl(const char *name, size_t length, int nominal_id, int is_union, int is_enum, NollType underlying){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_AGGREGATE;
    stmt->as.aggregate.name = copy_string(name, length);
    if (!stmt->as.aggregate.name){
        free(stmt);
        return NULL;
    }
    stmt->as.aggregate.nominal_id = nominal_id;
    stmt->as.aggregate.is_union = is_union;
    stmt->as.aggregate.is_enum = is_enum;
    stmt->as.aggregate.underlying = underlying;
    return stmt;
}
Stmt *stmt_while(Expr *condition, Stmt *body){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_WHILE;
    stmt->as.while_statement.condition = condition;
    stmt->as.while_statement.body = body;
    return stmt;
}
Stmt *stmt_for(Stmt *init, Expr *condition, Stmt *step, Stmt *body){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_FOR;
    stmt->as.for_statement.init = init;
    stmt->as.for_statement.condition = condition;
    stmt->as.for_statement.step = step;
    stmt->as.for_statement.body = body;
    return stmt;
}
Stmt *stmt_break(void){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_BREAK;
    return stmt;
}
Stmt *stmt_continue(void){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_CONTINUE;
    return stmt;
}
Stmt *stmt_defer(Stmt *body){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_DEFER;
    stmt->as.defer_stmt.stmt = body;
    return stmt;
}
Stmt *stmt_return(Expr *value){
    Stmt *stmt = calloc(1, sizeof(*stmt));
    if (!stmt)
        return NULL;
    stmt->kind = STMT_RETURN;
    stmt->as.return_statement.value = value;
    return stmt;
}
void stmt_free(Stmt *stmt){
    if (!stmt)
        return;
    free(stmt->import_path);
    free(stmt->import_alias);
    switch (stmt->kind){
    case STMT_EXPRESSION:
        expr_free(stmt->as.expression);
        break;
    case STMT_LET:
        free(stmt->as.let.name);
        expr_free(stmt->as.let.initializer);
        break;
    case STMT_EXTERN:
        free(stmt->as.function.name);
        for (size_t i = 0; i < stmt->as.function.parameter_count; i++)
            free(stmt->as.function.parameters[i]);
        free(stmt->as.function.parameters);
        free(stmt->as.function.parameter_types);
        break;
    case STMT_FUNCTION:
        free(stmt->as.function.name);
        for (size_t i = 0; i < stmt->as.function.parameter_count; i++)
            free(stmt->as.function.parameters[i]);
        free(stmt->as.function.parameters);
        free(stmt->as.function.parameter_types);
        stmt_free(stmt->as.function.body);
        break;
    case STMT_BLOCK:
        for (size_t i = 0; i < stmt->as.block.statement_count; i++)
            stmt_free(stmt->as.block.statements[i]);
        free(stmt->as.block.statements);
        break;
    case STMT_IF:
        expr_free(stmt->as.if_statement.condition);
        stmt_free(stmt->as.if_statement.then_branch);
        stmt_free(stmt->as.if_statement.else_branch);
        break;
    case STMT_FOR:
        stmt_free(stmt->as.for_statement.init);
        expr_free(stmt->as.for_statement.condition);
        stmt_free(stmt->as.for_statement.step);
        stmt_free(stmt->as.for_statement.body);
        break;
    case STMT_BREAK:
    case STMT_CONTINUE:
        break;
    case STMT_DEFER:
        stmt_free(stmt->as.defer_stmt.stmt);
        break;
    case STMT_ASSIGN_DEREF:
        expr_free(stmt->as.assign_deref.pointer);
        expr_free(stmt->as.assign_deref.value);
        break;
    case STMT_ASSIGN_FIELD:
        expr_free(stmt->as.assign_field.base);
        free(stmt->as.assign_field.field);
        expr_free(stmt->as.assign_field.value);
        break;
    case STMT_AGGREGATE:
        free(stmt->as.aggregate.name);
        break;
    case STMT_ASSIGN_INDEX:
        expr_free(stmt->as.assign_index.base);
        expr_free(stmt->as.assign_index.index);
        expr_free(stmt->as.assign_index.value);
        break;
    case STMT_ASSIGN:
        free(stmt->as.assign.name);
        expr_free(stmt->as.assign.value);
        break;
    case STMT_WHILE:
        expr_free(stmt->as.while_statement.condition);
        stmt_free(stmt->as.while_statement.body);
        break;
    case STMT_RETURN:
        expr_free(stmt->as.return_statement.value);
        break;
    }
    free(stmt);
}
