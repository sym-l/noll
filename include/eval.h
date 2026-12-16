/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef EVAL_H
#define EVAL_H
#include "ast.h"
#include "environment.h"
typedef enum {
    EVAL_OK,
    EVAL_INVALID_EXPRESSION,
    EVAL_INVALID_NUMBER,
    EVAL_UNDEFINED_SYMBOL,
    EVAL_DIVISION_BY_ZERO,
    EVAL_MATH_ERROR,
    EVAL_OUT_OF_MEMORY,
    EVAL_UNKNOWN_FUNCTION,
    EVAL_ARGUMENT_COUNT,
    EVAL_RECURSION_LIMIT,
    EVAL_LOOP_LIMIT,
    EVAL_RETURN,
    EVAL_BREAK,
    EVAL_CONTINUE,
    EVAL_PANIC
} EvalStatus;
int eval_is_builtin_function(const char *name);
EvalStatus eval_expression(const Expr *expr, const Environment *env, double *result);
EvalStatus eval_statement(const Stmt *stmt, Environment *env, double *result);
#endif
