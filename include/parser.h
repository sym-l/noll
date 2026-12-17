/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */

/* parser interface */

#ifndef PARSER_H
#define PARSER_H

#include <string.h>
#include "tokenizer.h"
#include "ast.h"

typedef struct ImportStack {
    char **paths;
    size_t depth;
    size_t capacity;
} ImportStack;
typedef struct {
    Lexer *lexer;
    Token current;
    size_t error_line;
    size_t error_column;
    const char *error_message;
    char error_buffer[192];
    char *base_dir;
    ImportStack *imports;
    const char *module_prefix;
    char module_aliases[64][64];
    size_t module_alias_count;
} Parser;

void parser_init(Parser *parser, Lexer *lexer);
/* Sets the directory imports resolve against (the directory of
 * the input file) and records the root file on the import
 * stack so cyclic imports are rejected. */
void parser_use_base_dir(Parser *parser, const char *input_path);
Expr *parser_parse_expression(Parser *parser);
Stmt *parser_parse_statement(Parser *parser);
/* Parses one statement and appends it to a statement list,
 * splicing imported files' statements in place instead of
 * nesting them in a block. Returns 1 on progress, 0 at EOF,
 * -1 on error. */
int parser_parse_statement_into(Parser *parser, Stmt ***items, size_t *count);
/* Like parser_parse_statement_into but keeps import blocks
 * intact (for the formatter, which must print the directive). */
int parser_parse_statement_into_keep_imports(Parser *parser, Stmt ***items, size_t *count);

#endif
