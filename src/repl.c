/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tokenizer.h"
#include "parser.h"
#include "eval.h"
#include "environment.h"
#include "linenoise.h"
#include "simplify.h"
#include "differentiate.h"
#include "semantic.h"
#include "ast_print.h"
static int get_history_path(char *path, size_t size){
    const char *home = getenv("HOME");
    if (!home || !home[0]) return 0;
    int len = snprintf(path, size, "%s/.noll_history", home);
    return len > 0 && (size_t)len < size;
}
static void print_eval_error(EvalStatus status){
    switch (status){
    case EVAL_INVALID_EXPRESSION: puts("error: invalid expression"); break;
    case EVAL_INVALID_NUMBER: puts("error: invalid number"); break;
    case EVAL_UNDEFINED_SYMBOL: puts("error: undefined symbol"); break;
    case EVAL_DIVISION_BY_ZERO: puts("error: division by zero"); break;
    case EVAL_MATH_ERROR: puts("error: math error"); break;
    case EVAL_OUT_OF_MEMORY: puts("error: out of memory"); break;
    case EVAL_UNKNOWN_FUNCTION: puts("error: unknown function"); break;
    case EVAL_ARGUMENT_COUNT: puts("error: invalid number of arguments"); break;
    case EVAL_RECURSION_LIMIT: puts("error: maximum evaluation depth exceeded"); break;
    case EVAL_LOOP_LIMIT: puts("error: loop iteration limit exceeded"); break;
    case EVAL_RETURN: puts("error: return outside function"); break;
    case EVAL_OK: break;
    }
}
static int is_simplify_call(const Stmt *stmt){
    if (!stmt || stmt->kind != STMT_EXPRESSION) return 0;
    const Expr *expr = stmt->as.expression;
    return expr && expr->kind == EXPR_CALL && strcmp(expr->as.call.name, "simplify") == 0;
}
static void handle_simplify(const Stmt *stmt){
    const Expr *call = stmt->as.expression;
    if (call->as.call.argument_count != 1){
        puts("error: simplify expects exactly one argument");
        return;
    }
    Expr *result = expr_simplify(call->as.call.arguments[0]);
    if (!result){
        puts("error: out of memory");
        return;
    }
    expr_print(stdout, result);
    putchar('\n');
    expr_free(result);
}
static int is_diff_call(const Stmt *stmt){
    if (!stmt || stmt->kind != STMT_EXPRESSION) return 0;
    const Expr *expr = stmt->as.expression;
    return expr && expr->kind == EXPR_CALL && strcmp(expr->as.call.name, "diff") == 0;
}
static void handle_diff(const Stmt *stmt){
    const Expr *call = stmt->as.expression;
    if (call->as.call.argument_count != 2){
        puts("error: diff expects exactly two arguments");
        return;
    }
    const Expr *variable = call->as.call.arguments[1];
    if (variable->kind != EXPR_SYMBOL){
        puts("error: diff second argument must be a variable");
        return;
    }
    Expr *result = NULL;
    DiffStatus status = expr_differentiate(call->as.call.arguments[0], variable->as.symbol.name, &result);
    if (status != DIFF_OK){
        printf("error: %s\n", diff_status_string(status));
        return;
    }
    expr_print(stdout, result);
    putchar('\n');
    expr_free(result);
}
int repl(void){
    char history_path[4096];
    int save_history = get_history_path(history_path, sizeof(history_path));
    linenoiseHistorySetMaxLen(1000);
    if (save_history) linenoiseHistoryLoad(history_path);
    Environment env;
    environment_init(&env);
    puts("Welcome to noll programming language REPL");
    puts("A lightweight language for symbolic and numerical mathematics");
    puts("Copyright (c) 2026, Voctl");
    puts("SPDX-License-Identifier: BSD-2-Clause\n");
    char *input;
    while ((input = linenoise("λ> ")) != NULL){
        if (input[0] == '\0'){
            linenoiseFree(input);
            continue;
        }
        linenoiseHistoryAdd(input);
        if (strcmp(input, "exit") == 0 || strcmp(input, "quit") == 0){
            linenoiseFree(input);
            break;
        }
        if (strcmp(input, "denis") == 0){
            puts("Holy Divine Intellect");
            linenoiseFree(input);
            continue;
        }
        Lexer lexer;
        Parser parser;
        lexer_init(&lexer, input);
        parser_init(&parser, &lexer);
        Stmt *stmt = parser_parse_statement(&parser);
        if (!stmt){
            if (parser.error_message)
                printf("error: %s at %zu:%zu\n", parser.error_message, parser.error_line, parser.error_column);
            else
                puts("error: invalid statement");
            linenoiseFree(input);
            continue;
        }
        if (parser.current.kind != TOKEN_EOF){
            if (parser.current.kind == TOKEN_INVALID)
                printf("error: invalid token at %zu:%zu\n", parser.current.line, parser.current.column);
            else
                printf("error: unexpected token '%.*s' at %zu:%zu\n", (int)parser.current.length, parser.current.start, parser.current.line, parser.current.column);
            stmt_free(stmt);
            linenoiseFree(input);
            continue;
        }
        linenoiseFree(input);
        if (is_simplify_call(stmt)){
            handle_simplify(stmt);
            stmt_free(stmt);
            continue;
        }
        if (is_diff_call(stmt)){
            handle_diff(stmt);
            stmt_free(stmt);
            continue;
        }
        SemanticDiagnostic diagnostic;
        SemanticStatus semantic = semantic_analyze_in_diag(stmt, &env, &diagnostic);
        if (semantic != SEMANTIC_OK){
            const char *name = NULL;
            if (diagnostic.expression && diagnostic.expression->kind == EXPR_SYMBOL)
                name = diagnostic.expression->as.symbol.name;
            else if (diagnostic.expression && diagnostic.expression->kind == EXPR_CALL)
                name = diagnostic.expression->as.call.name;
            else if (diagnostic.statement && diagnostic.statement->kind == STMT_ASSIGN)
                name = diagnostic.statement->as.assign.name;
            if (name)
                printf("error: %s '%s'", semantic_status_string(semantic), name);
            else
                printf("error: %s", semantic_status_string(semantic));
            if (diagnostic.function_name)
                printf(" in function '%s'", diagnostic.function_name);
            putchar('\n');
            if (diagnostic.line > 0)
                printf("  --> %zu:%zu\n", diagnostic.line, diagnostic.column);
            stmt_free(stmt);
            continue;
        }
        StmtKind kind = stmt->kind;
        double result;
        EvalStatus status = eval_statement(stmt, &env, &result);
        stmt_free(stmt);
        if (status != EVAL_OK){
            print_eval_error(status);
            continue;
        }
        if (kind == STMT_EXPRESSION || kind == STMT_BLOCK || kind == STMT_IF ||
            kind == STMT_ASSIGN || kind == STMT_WHILE)
            printf("%.15g\n", result);
    }
    environment_free(&env);
    if (save_history) linenoiseHistorySave(history_path);
    puts("goodbye!");
    return 0;
}
