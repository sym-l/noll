/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef TYPECHECK_H
#define TYPECHECK_H
#include <stddef.h>
#include "ast.h"
#include "noll_types.h"
/*
 * Static type checking for annotated programs. Unannotated code is
 * the legacy language: variables and parameters have type f64 and
 * comparison results are f64 values 0.0/1.0, exactly as the
 * interpreters have always evaluated them. An annotation introduces
 * a checked type; annotated i64 values are never implicitly
 * converted to or from f64 (an integer literal is the one exception:
 * it is compatible with both). Conversions are written explicitly
 * with the to_i64/to_f64 builtins.
 */
typedef enum {
    TYPECHECK_OK,
    TYPECHECK_TYPE_MISMATCH,
    TYPECHECK_UNDEFINED_VARIABLE,
    TYPECHECK_UNDEFINED_FUNCTION,
    TYPECHECK_WRONG_ARGUMENT_COUNT,
    TYPECHECK_INVALID_RETURN,
    TYPECHECK_UNSUPPORTED_TYPE,
    TYPECHECK_INVALID_EXPRESSION,
    TYPECHECK_PRIVATE_ACCESS,
    TYPECHECK_OUT_OF_MEMORY
} TypecheckStatus;
typedef struct {
    TypecheckStatus status;
    const Stmt *statement;
    const Expr *expression;
    const char *function_name;
    NollTypeRef expected;
    NollTypeRef actual;
    size_t line;
    size_t column;
} TypeDiagnostic;
TypecheckStatus typecheck_statement(const Stmt *statement, TypeDiagnostic *diagnostic);
const char *typecheck_status_string(TypecheckStatus status);
#endif
