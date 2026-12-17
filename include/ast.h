/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef AST_H
#define AST_H
#include <stddef.h>
#include "noll_types.h"
typedef enum {
    EXPR_NUMBER,
    EXPR_BOOL,
    EXPR_NULL,
    EXPR_SYMBOL,
    EXPR_UNARY,
    EXPR_BINARY,
    EXPR_INDEX,
    EXPR_FIELD,
    EXPR_STRUCT_INIT,
    EXPR_SIZEOF,
    EXPR_ARRAY_INIT,
    EXPR_CALL,
    EXPR_CHAR,
    EXPR_STRING,
    EXPR_VARIANT_CTOR,
    EXPR_MATCH,
    EXPR_TRY
} ExprKind;
typedef enum {
    UNARY_POSITIVE,
    UNARY_NEGATIVE,
    UNARY_NOT,
    UNARY_DEREF,
    UNARY_ADDR
} UnaryOp;
typedef enum {
    BINARY_ADD,
    BINARY_SUB,
    BINARY_MUL,
    BINARY_DIV,
    BINARY_POW,
    BINARY_EQ,
    BINARY_NE,
    BINARY_LT,
    BINARY_LE,
    BINARY_GT,
    BINARY_GE,
    BINARY_AND,
    BINARY_OR,
    BINARY_MOD
} BinaryOp;
typedef struct Expr Expr;
typedef struct {
    int nominal_id;
    char *variant;
    char **bindings;
    size_t binding_count;
    Expr *result;
    int wildcard;
} MatchArm;
struct Expr {
    ExprKind kind;
    size_t line;
    size_t column;
    union {
        struct { char *lexeme; } number;
        struct { int value; } boolean;
        struct { Expr *base; Expr *index; } index;
        struct { Expr *base; char *field; } field;
        struct { int nominal_id; char **field_names; Expr **values; size_t field_count; } struct_init;
        struct { NollTypeRef type; int mode; char *field_name; } type_size;
        struct { Expr **elements; size_t element_count; } array_init;
        struct { char *name; } symbol;
        struct { unsigned char value; } character;
        struct { char *bytes; size_t length; } str;
        struct { int nominal_id; char *variant; Expr **arguments; size_t argument_count; } variant_ctor;
        struct { Expr *scrutinee; MatchArm *arms; size_t arm_count; } match;
        struct { Expr *operand; } try_expr;
        struct { UnaryOp op; Expr *operand; } unary;
        struct { BinaryOp op; Expr *left; Expr *right; } binary;
        struct {
            char *name;
            Expr **arguments;
            size_t argument_count;
        } call;
    } as;
};
typedef enum {
    STMT_EXPRESSION,
    STMT_LET,
    STMT_FUNCTION,
    STMT_EXTERN,
    STMT_AGGREGATE,
    STMT_BLOCK,
    STMT_IF,
    STMT_ASSIGN,
    STMT_ASSIGN_DEREF,
    STMT_ASSIGN_INDEX,
    STMT_ASSIGN_FIELD,
    STMT_WHILE,
    STMT_RETURN,
    STMT_FOR,
    STMT_BREAK,
    STMT_CONTINUE,
    STMT_DEFER
} StmtKind;
typedef struct Stmt Stmt;
struct Stmt {
    StmtKind kind;
    size_t line;
    size_t column;
    int is_import;
    int is_pub;
    int is_private;
    int module_id;
    char *import_path;
    char *import_alias;
    union {
        Expr *expression;
        struct {
            char *name;
            Expr *initializer;
            NollTypeRef type;
        } let;
        struct {
            char *name;
            char **parameters;
            size_t parameter_count;
            NollTypeRef *parameter_types;
            NollTypeRef return_type;
            Stmt *body;
        } function;
        struct {
            Stmt **statements;
            size_t statement_count;
        } block;
        struct {
            Expr *condition;
            Stmt *then_branch;
            Stmt *else_branch;
        } if_statement;
        struct {
            char *name;
            Expr *value;
        } assign;
        struct {
            Expr *pointer;
            Expr *value;
        } assign_deref;
        struct {
            Expr *base;
            Expr *index;
            Expr *value;
        } assign_index;
        struct {
            Expr *base;
            char *field;
            Expr *value;
        } assign_field;
        struct {
            char *name;
            int nominal_id;
            int is_union;
            int is_enum;
            NollType underlying;
        } aggregate;
        struct {
            Stmt *stmt;
        } defer_stmt;
        struct {
            Expr *condition;
            Stmt *body;
        } while_statement;
        struct { Stmt *init; Expr *condition; Stmt *step; Stmt *body; } for_statement;
        struct {
            Expr *value;
        } return_statement;
    } as;
};
Expr *expr_number(const char *lexeme, size_t length);
/* Exact integer-literal helpers. An integer literal is a lexeme of
 * decimal digits only (the lexer produces no radix prefixes). Its
 * magnitude accumulates in uint64_t, wrapping modulo 2^64 exactly
 * like the language's wrapping integer overflow; conversion to
 * int64_t is by bit pattern, never through double. */
int noll_int_literal_is_integer(const char *lexeme);
int64_t noll_parse_int_literal_bits(const char *lexeme);
Expr *expr_bool(int value);
Expr *expr_symbol(const char *name, size_t length);
Expr *expr_unary(UnaryOp op, Expr *operand);
Expr *expr_binary(BinaryOp op, Expr *left, Expr *right);
Expr *expr_call(const char *name, size_t length, Expr **arguments, size_t argument_count);
Expr *expr_null(void);
Expr *expr_char(unsigned char value);
Expr *expr_string(const char *bytes, size_t length);
Expr *expr_variant_ctor(int nominal_id, const char *variant, size_t variant_length, Expr **arguments, size_t argument_count);
Expr *expr_match(Expr *scrutinee, MatchArm *arms, size_t arm_count);
Expr *expr_try(Expr *operand);
Expr *expr_index(Expr *base, Expr *index);
Expr *expr_array_init(Expr **elements, size_t element_count);
Expr *expr_field(Expr *base, const char *field, size_t field_length);
Expr *expr_struct_init(int nominal_id, char **field_names, Expr **values, size_t field_count);
Expr *expr_type_size(NollTypeRef type, int mode, const char *field_name, size_t field_length);
void expr_free(Expr *expr);
Stmt *stmt_expression(Expr *expression);
Stmt *stmt_let(const char *name, size_t length, Expr *initializer);
Stmt *stmt_function(const char *name, size_t length, char **parameters, size_t parameter_count, Stmt *body);
Stmt *stmt_extern_decl(const char *name, size_t length, char **parameters, size_t parameter_count, NollTypeRef *parameter_types, NollTypeRef return_type);
Stmt *stmt_block(Stmt **statements, size_t statement_count);
Stmt *stmt_if(Expr *condition, Stmt *then_branch, Stmt *else_branch);
Stmt *stmt_assign(const char *name, size_t length, Expr *value);
Stmt *stmt_assign_deref(Expr *pointer, Expr *value);
Stmt *stmt_assign_index(Expr *base, Expr *index, Expr *value);
Stmt *stmt_assign_field(Expr *base, const char *field, size_t field_length, Expr *value);
Stmt *stmt_aggregate_decl(const char *name, size_t length, int nominal_id, int is_union, int is_enum, NollType underlying);
Stmt *stmt_while(Expr *condition, Stmt *body);
Stmt *stmt_return(Expr *value);
Stmt *stmt_for(Stmt *init, Expr *condition, Stmt *step, Stmt *body);
Stmt *stmt_break(void);
Stmt *stmt_continue(void);
Stmt *stmt_defer(Stmt *body);
void stmt_free(Stmt *stmt);
#endif
