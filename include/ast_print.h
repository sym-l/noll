/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef AST_PRINT_H
#define AST_PRINT_H
#include <stdio.h>
#include "ast.h"
void expr_print(FILE *stream, const Expr *expr);
void stmt_print(FILE *stream, const Stmt *stmt);
#endif
