/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <string.h>
#include "semantic.h"
#include "eval.h"
static int scope_has_variable(const Environment *scope, const char *name){
    double value = 0.0;
    return environment_get(scope, name, &value);
}
static int scope_has_function(const Environment *scope, const char *name){
    if (eval_is_builtin_function(name))
        return 1;
    if (environment_get_function(scope, name))
        return 1;
    return scope_has_variable(scope, name);
}
static SemanticStatus declare_name(Environment *scope, const char *name){
    if (!name || !name[0])
        return SEMANTIC_INVALID_EXPRESSION;
    if (!environment_set(scope, name, 0.0))
        return SEMANTIC_OUT_OF_MEMORY;
    return SEMANTIC_OK;
}
static void diag_set_expr(SemanticDiagnostic *diag, SemanticStatus status, const Expr *expr, const char *function_name){
    if (!diag || diag->status != SEMANTIC_OK)
        return;
    diag->status = status;
    diag->statement = NULL;
    diag->expression = expr;
    diag->function_name = function_name;
    diag->line = expr ? expr->line : 0;
    diag->column = expr ? expr->column : 0;
}
static void diag_set_stmt(SemanticDiagnostic *diag, SemanticStatus status, const Stmt *stmt, const char *function_name){
    if (!diag || diag->status != SEMANTIC_OK)
        return;
    diag->status = status;
    diag->statement = stmt;
    diag->expression = NULL;
    diag->function_name = function_name;
    diag->line = stmt ? stmt->line : 0;
    diag->column = stmt ? stmt->column : 0;
}
static SemanticStatus analyze_expr(const Expr *expr, const Environment *scope, SemanticDiagnostic *diag, const char *function_name);
static SemanticStatus analyze_stmt(const Stmt *stmt, Environment *scope, int in_function, SemanticDiagnostic *diag, const char *function_name);
static SemanticStatus analyze_expr(const Expr *expr, const Environment *scope, SemanticDiagnostic *diag, const char *function_name){
    if (!expr){
        diag_set_expr(diag, SEMANTIC_INVALID_EXPRESSION, expr, function_name);
        return SEMANTIC_INVALID_EXPRESSION;
    }
    switch (expr->kind){
    case EXPR_NUMBER:
        return SEMANTIC_OK;
    case EXPR_BOOL:
    case EXPR_NULL:
    case EXPR_CHAR:
    case EXPR_STRING:
        return SEMANTIC_OK;
    case EXPR_INDEX: {
        SemanticStatus status = analyze_expr(expr->as.index.base, scope, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        return analyze_expr(expr->as.index.index, scope, diag, function_name);
    }
    case EXPR_SIZEOF:
        return SEMANTIC_OK;
    case EXPR_FIELD: {
        if (expr->as.field.base->kind == EXPR_SYMBOL){
            const char *base_name = expr->as.field.base->as.symbol.name;
            int nominal_id = base_name ? noll_types_find(base_name, strlen(base_name)) : -1;
            const NollNominal *entry = nominal_id >= 0 ? noll_types_nominal(nominal_id) : NULL;
            if (entry && entry->is_enum && !scope_has_variable(scope, base_name))
                return SEMANTIC_OK;
        }
        return analyze_expr(expr->as.field.base, scope, diag, function_name);
    }
    case EXPR_TRY:
        return analyze_expr(expr->as.try_expr.operand, scope, diag, function_name);
    case EXPR_VARIANT_CTOR: {
        for (size_t i = 0; i < expr->as.variant_ctor.argument_count; i++){
            SemanticStatus status = analyze_expr(expr->as.variant_ctor.arguments[i], scope, diag, function_name);
            if (status != SEMANTIC_OK)
                return status;
        }
        return SEMANTIC_OK;
    }
    case EXPR_MATCH: {
        SemanticStatus status = analyze_expr(expr->as.match.scrutinee, scope, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        for (size_t a = 0; a < expr->as.match.arm_count; a++){
            Environment local;
            environment_init_scope(&local, scope);
            const MatchArm *arm = &expr->as.match.arms[a];
            for (size_t b = 0; b < arm->binding_count; b++){
                if (strcmp(arm->bindings[b], "_") != 0)
                    environment_set(&local, arm->bindings[b], 0.0);
            }
            status = analyze_expr(arm->result, &local, diag, function_name);
            environment_free(&local);
            if (status != SEMANTIC_OK)
                return status;
        }
        return SEMANTIC_OK;
    }
    case EXPR_STRUCT_INIT: {
        for (size_t i = 0; i < expr->as.struct_init.field_count; i++){
            SemanticStatus status = analyze_expr(expr->as.struct_init.values[i], scope, diag, function_name);
            if (status != SEMANTIC_OK)
                return status;
        }
        return SEMANTIC_OK;
    }
    case EXPR_ARRAY_INIT: {
        for (size_t i = 0; i < expr->as.array_init.element_count; i++){
            SemanticStatus status = analyze_expr(expr->as.array_init.elements[i], scope, diag, function_name);
            if (status != SEMANTIC_OK)
                return status;
        }
        return SEMANTIC_OK;
    }
    case EXPR_SYMBOL:
        if (!expr->as.symbol.name || !expr->as.symbol.name[0]){
            diag_set_expr(diag, SEMANTIC_INVALID_EXPRESSION, expr, function_name);
            return SEMANTIC_INVALID_EXPRESSION;
        }
        if (!scope_has_variable(scope, expr->as.symbol.name) && !scope_has_function(scope, expr->as.symbol.name)){
            diag_set_expr(diag, SEMANTIC_UNDEFINED_VARIABLE, expr, function_name);
            return SEMANTIC_UNDEFINED_VARIABLE;
        }
        return SEMANTIC_OK;
    case EXPR_UNARY:
        return analyze_expr(expr->as.unary.operand, scope, diag, function_name);
    case EXPR_BINARY: {
        SemanticStatus status = analyze_expr(expr->as.binary.left, scope, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        return analyze_expr(expr->as.binary.right, scope, diag, function_name);
    }
    case EXPR_CALL: {
        if (!expr->as.call.name || !expr->as.call.name[0]){
            diag_set_expr(diag, SEMANTIC_INVALID_EXPRESSION, expr, function_name);
            return SEMANTIC_INVALID_EXPRESSION;
        }
        if (expr->as.call.argument_count && !expr->as.call.arguments){
            diag_set_expr(diag, SEMANTIC_INVALID_EXPRESSION, expr, function_name);
            return SEMANTIC_INVALID_EXPRESSION;
        }
        if (!scope_has_function(scope, expr->as.call.name)){
            diag_set_expr(diag, SEMANTIC_UNDEFINED_FUNCTION, expr, function_name);
            return SEMANTIC_UNDEFINED_FUNCTION;
        }
        if (eval_is_builtin_function(expr->as.call.name)){
            size_t expected = strcmp(expr->as.call.name, "input") == 0 ? 0 :
                              (strcmp(expr->as.call.name, "pow") == 0 || strcmp(expr->as.call.name, "ptr_add") == 0) ? 2 : 1;
            if (expr->as.call.argument_count != expected){
                diag_set_expr(diag, SEMANTIC_INVALID_EXPRESSION, expr, function_name);
                return SEMANTIC_INVALID_EXPRESSION;
            }
        }
        for (size_t i = 0; i < expr->as.call.argument_count; i++){
            SemanticStatus status = analyze_expr(expr->as.call.arguments[i], scope, diag, function_name);
            if (status != SEMANTIC_OK)
                return status;
        }
        return SEMANTIC_OK;
    }
    }
    return SEMANTIC_INVALID_EXPRESSION;
}
static SemanticStatus analyze_function_params(const Stmt *stmt){
    size_t count = stmt->as.function.parameter_count;
    if (count && !stmt->as.function.parameters)
        return SEMANTIC_INVALID_EXPRESSION;
    for (size_t i = 0; i < count; i++){
        const char *name = stmt->as.function.parameters[i];
        if (!name || !name[0])
            return SEMANTIC_INVALID_EXPRESSION;
        for (size_t j = 0; j < i; j++){
            if (strcmp(stmt->as.function.parameters[j], name) == 0)
                return SEMANTIC_DUPLICATE_PARAMETER;
        }
    }
    return SEMANTIC_OK;
}
static SemanticStatus analyze_block(const Stmt *stmt, Environment *scope, int in_function, SemanticDiagnostic *diag, const char *function_name){
    if (stmt->as.block.statement_count && !stmt->as.block.statements)
        return SEMANTIC_INVALID_EXPRESSION;
    Environment local;
    environment_init_scope(&local, scope);
    SemanticStatus status = SEMANTIC_OK;
    /* Function names are visible throughout the block (allows mutual recursion). */
    for (size_t i = 0; i < stmt->as.block.statement_count && status == SEMANTIC_OK; i++){
        const Stmt *child = stmt->as.block.statements[i];
        if (child && child->kind == STMT_FUNCTION)
            status = declare_name(&local, child->as.function.name);
    }
    for (size_t i = 0; i < stmt->as.block.statement_count && status == SEMANTIC_OK; i++)
        status = analyze_stmt(stmt->as.block.statements[i], &local, in_function, diag, function_name);
    environment_free(&local);
    return status;
}
static SemanticStatus analyze_stmt(const Stmt *stmt, Environment *scope, int in_function, SemanticDiagnostic *diag, const char *function_name){
    if (!stmt){
        diag_set_stmt(diag, SEMANTIC_INVALID_EXPRESSION, stmt, function_name);
        return SEMANTIC_INVALID_EXPRESSION;
    }
    switch (stmt->kind){
    case STMT_EXPRESSION:
        return analyze_expr(stmt->as.expression, scope, diag, function_name);
    case STMT_LET: {
        if (!stmt->as.let.name || !stmt->as.let.name[0]){
            diag_set_stmt(diag, SEMANTIC_INVALID_EXPRESSION, stmt, function_name);
            return SEMANTIC_INVALID_EXPRESSION;
        }
        SemanticStatus status = analyze_expr(stmt->as.let.initializer, scope, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        return declare_name(scope, stmt->as.let.name);
    }
    case STMT_EXTERN: {
        if (!stmt->as.function.name || !stmt->as.function.name[0]){
            diag_set_stmt(diag, SEMANTIC_INVALID_EXPRESSION, stmt, function_name);
            return SEMANTIC_INVALID_EXPRESSION;
        }
        SemanticStatus status = analyze_function_params(stmt);
        if (status != SEMANTIC_OK){
            diag_set_stmt(diag, status, stmt, function_name);
            return status;
        }
        return declare_name(scope, stmt->as.function.name);
    }
    case STMT_FUNCTION: {
        if (!stmt->as.function.name || !stmt->as.function.name[0]){
            diag_set_stmt(diag, SEMANTIC_INVALID_EXPRESSION, stmt, function_name);
            return SEMANTIC_INVALID_EXPRESSION;
        }
        SemanticStatus status = analyze_function_params(stmt);
        if (status != SEMANTIC_OK){
            diag_set_stmt(diag, status, stmt, function_name);
            return status;
        }
        /* Declared before the body is analyzed so recursion resolves. */
        status = declare_name(scope, stmt->as.function.name);
        if (status != SEMANTIC_OK)
            return status;
        Environment local;
        environment_init_scope(&local, scope);
        for (size_t i = 0; i < stmt->as.function.parameter_count && status == SEMANTIC_OK; i++)
            status = declare_name(&local, stmt->as.function.parameters[i]);
        if (status == SEMANTIC_OK)
            status = analyze_stmt(stmt->as.function.body, &local, 1, diag, stmt->as.function.name);
        environment_free(&local);
        return status;
    }
    case STMT_BLOCK:
        return analyze_block(stmt, scope, in_function, diag, function_name);
    case STMT_IF: {
        SemanticStatus status = analyze_expr(stmt->as.if_statement.condition, scope, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        status = analyze_stmt(stmt->as.if_statement.then_branch, scope, in_function, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        if (stmt->as.if_statement.else_branch)
            return analyze_stmt(stmt->as.if_statement.else_branch, scope, in_function, diag, function_name);
        return SEMANTIC_OK;
    }
    case STMT_ASSIGN: {
        if (!stmt->as.assign.name || !stmt->as.assign.name[0]){
            diag_set_stmt(diag, SEMANTIC_INVALID_EXPRESSION, stmt, function_name);
            return SEMANTIC_INVALID_EXPRESSION;
        }
        SemanticStatus status = analyze_expr(stmt->as.assign.value, scope, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        if (!scope_has_variable(scope, stmt->as.assign.name)){
            diag_set_stmt(diag, SEMANTIC_INVALID_ASSIGNMENT, stmt, function_name);
            return SEMANTIC_INVALID_ASSIGNMENT;
        }
        return SEMANTIC_OK;
    }
    case STMT_AGGREGATE:
        return SEMANTIC_OK;
    case STMT_ASSIGN_FIELD: {
        if (!stmt->as.assign_field.base || !stmt->as.assign_field.field || !stmt->as.assign_field.value){
            diag_set_stmt(diag, SEMANTIC_INVALID_EXPRESSION, stmt, function_name);
            return SEMANTIC_INVALID_EXPRESSION;
        }
        SemanticStatus status = analyze_expr(stmt->as.assign_field.base, scope, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        return analyze_expr(stmt->as.assign_field.value, scope, diag, function_name);
    }
    case STMT_ASSIGN_DEREF: {
        if (!stmt->as.assign_deref.pointer || !stmt->as.assign_deref.value){
            diag_set_stmt(diag, SEMANTIC_INVALID_EXPRESSION, stmt, function_name);
            return SEMANTIC_INVALID_EXPRESSION;
        }
        SemanticStatus status = analyze_expr(stmt->as.assign_deref.pointer, scope, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        return analyze_expr(stmt->as.assign_deref.value, scope, diag, function_name);
    }
    case STMT_ASSIGN_INDEX: {
        if (!stmt->as.assign_index.base || !stmt->as.assign_index.index || !stmt->as.assign_index.value){
            diag_set_stmt(diag, SEMANTIC_INVALID_EXPRESSION, stmt, function_name);
            return SEMANTIC_INVALID_EXPRESSION;
        }
        SemanticStatus status = analyze_expr(stmt->as.assign_index.base, scope, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        status = analyze_expr(stmt->as.assign_index.index, scope, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        return analyze_expr(stmt->as.assign_index.value, scope, diag, function_name);
    }
    case STMT_WHILE: {
        SemanticStatus status = analyze_expr(stmt->as.while_statement.condition, scope, diag, function_name);
        if (status != SEMANTIC_OK)
            return status;
        return analyze_stmt(stmt->as.while_statement.body, scope, in_function, diag, function_name);
    }
    case STMT_FOR: {
        Environment local;
        environment_init_scope(&local, scope);
        SemanticStatus status = SEMANTIC_OK;
        if (stmt->as.for_statement.init)
            status = analyze_stmt(stmt->as.for_statement.init, &local, in_function, diag, function_name);
        if (status == SEMANTIC_OK && stmt->as.for_statement.condition)
            status = analyze_expr(stmt->as.for_statement.condition, &local, diag, function_name);
        if (status == SEMANTIC_OK)
            status = analyze_stmt(stmt->as.for_statement.body, &local, in_function, diag, function_name);
        if (status == SEMANTIC_OK && stmt->as.for_statement.step)
            status = analyze_stmt(stmt->as.for_statement.step, &local, in_function, diag, function_name);
        environment_free(&local);
        return status;
    }
    case STMT_BREAK:
    case STMT_CONTINUE:
        return SEMANTIC_OK;
    case STMT_DEFER:
        return analyze_stmt(stmt->as.defer_stmt.stmt, scope, in_function, diag, function_name);
    case STMT_RETURN: {
        if (!in_function){
            diag_set_stmt(diag, SEMANTIC_INVALID_RETURN, stmt, function_name);
            return SEMANTIC_INVALID_RETURN;
        }
        if (stmt->as.return_statement.value)
            return analyze_expr(stmt->as.return_statement.value, scope, diag, function_name);
        return SEMANTIC_OK;
    }
    }
    return SEMANTIC_INVALID_EXPRESSION;
}
SemanticStatus semantic_analyze_in_diag(const Stmt *statement, const Environment *environment, SemanticDiagnostic *diagnostic){
    if (diagnostic)
        memset(diagnostic, 0, sizeof(*diagnostic));
    if (!statement){
        if (diagnostic)
            diagnostic->status = SEMANTIC_INVALID_EXPRESSION;
        return SEMANTIC_INVALID_EXPRESSION;
    }
    Environment root;
    environment_init_scope(&root, environment);
    SemanticStatus status = analyze_stmt(statement, &root, 0, diagnostic, NULL);
    environment_free(&root);
    if (diagnostic && diagnostic->status == SEMANTIC_OK)
        diagnostic->status = status;
    return status;
}
SemanticStatus semantic_analyze_in(const Stmt *statement, const Environment *environment){
    return semantic_analyze_in_diag(statement, environment, NULL);
}
SemanticStatus semantic_analyze(const Stmt *statement){
    return semantic_analyze_in(statement, NULL);
}
const char *semantic_status_string(SemanticStatus status){
    switch (status){
    case SEMANTIC_OK: return "ok";
    case SEMANTIC_UNDEFINED_VARIABLE: return "undefined variable";
    case SEMANTIC_UNDEFINED_FUNCTION: return "undefined function";
    case SEMANTIC_DUPLICATE_PARAMETER: return "duplicate parameter";
    case SEMANTIC_INVALID_RETURN: return "return outside function";
    case SEMANTIC_INVALID_ASSIGNMENT: return "invalid assignment";
    case SEMANTIC_INVALID_EXPRESSION: return "invalid expression";
    case SEMANTIC_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid expression";
}
