/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "ir_lower.h"
#include "eval.h"
#include "parser.h"
#include "tokenizer.h"


static int expr_is_int_const_bits(const Expr *expr, int64_t bits);
/* ---- Canonical induction-loop reduction (Round 12) ----
 * Recognizes, inside a block:
 *   let i: i64 = I0;  (I0 a literal 0 or 1)
 *   ... let s: i64 = <anything>; ... (declared before the loop)
 *   while (i < B) { s = s + i; i = i + 1; }      (or i <= B, I0==1)
 * where B is an i64 symbol distinct from i and s, i is referenced
 * nowhere else in the enclosing function (so its final value is
 * unobservable), and neither i nor s is address-taken.
 * The loop is replaced by a closed form evaluated with wrapping
 * i64 arithmetic. Exactness: the loop sum modulo 2^64 equals the
 * mathematical sum modulo 2^64; the triangular term is factored
 * so the even factor is halved before multiplying (no spurious
 * overflow), trips is only computed under a bound >= I0 guard
 * (so trips never wraps), and (trips+1) is only formed where
 * trips <= INT64_MAX-1 is guaranteed by the guard and I0 <= 1. */
typedef struct {
    const char *name;
    NollTypeRef type;
    int has_const;
    int64_t const_val;
} LoopBinding;
typedef struct {
    LoopBinding *items;
    size_t count;
    size_t capacity;
    const Stmt *function_root;
    int oom;
} LoopWalk;
static void loop_walk_push(LoopWalk *walk, const char *name, NollTypeRef type, int has_const, int64_t const_val){
    if (walk->count == walk->capacity){
        size_t next = walk->capacity ? walk->capacity * 2 : 32;
        LoopBinding *grown = realloc(walk->items, next * sizeof(*grown));
        if (!grown){
            walk->oom = 1;
            return;
        }
        walk->items = grown;
        walk->capacity = next;
    }
    walk->items[walk->count].name = name;
    walk->items[walk->count].type = type;
    walk->items[walk->count].has_const = has_const;
    walk->items[walk->count].const_val = const_val;
    walk->count++;
}
static const LoopBinding *loop_walk_find(const LoopWalk *walk, const char *name){
    for (size_t i = walk->count; i > 0; i--)
        if (strcmp(walk->items[i - 1].name, name) == 0)
            return &walk->items[i - 1];
    return NULL;
}
static void expr_count_symbol_refs(const Expr *expr, const char *name, size_t *count, int *address_taken){
    if (!expr)
        return;
    switch (expr->kind){
    case EXPR_SYMBOL:
        if (strcmp(expr->as.symbol.name, name) == 0)
            (*count)++;
        break;
    case EXPR_INDEX:
        expr_count_symbol_refs(expr->as.index.base, name, count, address_taken);
        expr_count_symbol_refs(expr->as.index.index, name, count, address_taken);
        break;
    case EXPR_FIELD:
        expr_count_symbol_refs(expr->as.field.base, name, count, address_taken);
        break;
    case EXPR_STRUCT_INIT:
        for (size_t i = 0; i < expr->as.struct_init.field_count; i++)
            expr_count_symbol_refs(expr->as.struct_init.values[i], name, count, address_taken);
        break;
    case EXPR_ARRAY_INIT:
        for (size_t i = 0; i < expr->as.array_init.element_count; i++)
            expr_count_symbol_refs(expr->as.array_init.elements[i], name, count, address_taken);
        break;
    case EXPR_VARIANT_CTOR:
        for (size_t i = 0; i < expr->as.variant_ctor.argument_count; i++)
            expr_count_symbol_refs(expr->as.variant_ctor.arguments[i], name, count, address_taken);
        break;
    case EXPR_MATCH:
        expr_count_symbol_refs(expr->as.match.scrutinee, name, count, address_taken);
        for (size_t i = 0; i < expr->as.match.arm_count; i++)
            expr_count_symbol_refs(expr->as.match.arms[i].result, name, count, address_taken);
        break;
    case EXPR_TRY:
        expr_count_symbol_refs(expr->as.try_expr.operand, name, count, address_taken);
        break;
    case EXPR_UNARY:
        if (expr->as.unary.op == UNARY_ADDR && expr->as.unary.operand &&
            expr->as.unary.operand->kind == EXPR_SYMBOL &&
            strcmp(expr->as.unary.operand->as.symbol.name, name) == 0)
            *address_taken = 1;
        expr_count_symbol_refs(expr->as.unary.operand, name, count, address_taken);
        break;
    case EXPR_BINARY:
        expr_count_symbol_refs(expr->as.binary.left, name, count, address_taken);
        expr_count_symbol_refs(expr->as.binary.right, name, count, address_taken);
        break;
    case EXPR_CALL:
        for (size_t i = 0; i < expr->as.call.argument_count; i++)
            expr_count_symbol_refs(expr->as.call.arguments[i], name, count, address_taken);
        break;
    default:
        break;
    }
}
static void stmt_count_symbol_refs(const Stmt *stmt, const char *name, size_t *count, int *address_taken);
static void stmt_count_symbol_refs_block(const Stmt *stmt, const char *name, size_t *count, int *address_taken){
    if (!stmt)
        return;
    switch (stmt->kind){
    case STMT_BLOCK:
        for (size_t i = 0; i < stmt->as.block.statement_count; i++)
            stmt_count_symbol_refs(stmt->as.block.statements[i], name, count, address_taken);
        break;
    case STMT_FUNCTION:
        stmt_count_symbol_refs(stmt->as.function.body, name, count, address_taken);
        break;
    case STMT_IF:
        expr_count_symbol_refs(stmt->as.if_statement.condition, name, count, address_taken);
        stmt_count_symbol_refs(stmt->as.if_statement.then_branch, name, count, address_taken);
        stmt_count_symbol_refs(stmt->as.if_statement.else_branch, name, count, address_taken);
        break;
    case STMT_WHILE:
        expr_count_symbol_refs(stmt->as.while_statement.condition, name, count, address_taken);
        stmt_count_symbol_refs(stmt->as.while_statement.body, name, count, address_taken);
        break;
    case STMT_FOR:
        stmt_count_symbol_refs(stmt->as.for_statement.init, name, count, address_taken);
        expr_count_symbol_refs(stmt->as.for_statement.condition, name, count, address_taken);
        stmt_count_symbol_refs(stmt->as.for_statement.step, name, count, address_taken);
        stmt_count_symbol_refs(stmt->as.for_statement.body, name, count, address_taken);
        break;
    case STMT_LET:
        expr_count_symbol_refs(stmt->as.let.initializer, name, count, address_taken);
        break;
    case STMT_ASSIGN:
        expr_count_symbol_refs(stmt->as.assign.value, name, count, address_taken);
        break;
    case STMT_ASSIGN_DEREF:
        expr_count_symbol_refs(stmt->as.assign_deref.pointer, name, count, address_taken);
        expr_count_symbol_refs(stmt->as.assign_deref.value, name, count, address_taken);
        break;
    case STMT_ASSIGN_INDEX:
        expr_count_symbol_refs(stmt->as.assign_index.base, name, count, address_taken);
        expr_count_symbol_refs(stmt->as.assign_index.index, name, count, address_taken);
        expr_count_symbol_refs(stmt->as.assign_index.value, name, count, address_taken);
        break;
    case STMT_ASSIGN_FIELD:
        expr_count_symbol_refs(stmt->as.assign_field.base, name, count, address_taken);
        expr_count_symbol_refs(stmt->as.assign_field.value, name, count, address_taken);
        break;
    case STMT_EXPRESSION:
        expr_count_symbol_refs(stmt->as.expression, name, count, address_taken);
        break;
    case STMT_RETURN:
        expr_count_symbol_refs(stmt->as.return_statement.value, name, count, address_taken);
        break;
    default:
        break;
    }
}
static void stmt_count_symbol_refs(const Stmt *stmt, const char *name, size_t *count, int *address_taken){
    stmt_count_symbol_refs_block(stmt, name, count, address_taken);
}
static int loop_binding_is_i64(const LoopBinding *binding){
    return binding && binding->type.kind == NOLL_TYPE_REF_SCALAR && binding->type.scalar == NOLL_TYPE_I64;
}
static int loop_expr_is_symbol(const Expr *expr, const char *name){
    return expr && expr->kind == EXPR_SYMBOL && expr->as.symbol.name && strcmp(expr->as.symbol.name, name) == 0;
}
static int loop_reduce_while_in_block(LoopWalk *walk, Stmt *block, size_t index){
    Stmt *stmt = block->as.block.statements[index];
    if (!stmt || stmt->kind != STMT_WHILE)
        return 0;
    const Expr *cond = stmt->as.while_statement.condition;
    if (!cond || cond->kind != EXPR_BINARY ||
        (cond->as.binary.op != BINARY_LT && cond->as.binary.op != BINARY_LE))
        return 0;
    int is_le = cond->as.binary.op == BINARY_LE;
    if (!loop_expr_is_symbol(cond->as.binary.left, cond->as.binary.left->as.symbol.name) ||
        cond->as.binary.left->kind != EXPR_SYMBOL)
        return 0;
    const char *iname = cond->as.binary.left->as.symbol.name;
    if (cond->as.binary.right->kind != EXPR_SYMBOL || !cond->as.binary.right->as.symbol.name)
        return 0;
    const char *bound = cond->as.binary.right->as.symbol.name;
    const Stmt *body = stmt->as.while_statement.body;
    if (!body || body->kind != STMT_BLOCK || body->as.block.statement_count != 2)
        return 0;
    const Stmt *assign_s = body->as.block.statements[0];
    const Stmt *assign_i = body->as.block.statements[1];
    if (!assign_s || assign_s->kind != STMT_ASSIGN || !assign_i || assign_i->kind != STMT_ASSIGN)
        return 0;
    const char *sname = assign_s->as.assign.name;
    if (!sname || strcmp(assign_i->as.assign.name, iname) != 0 ||
        strcmp(sname, iname) == 0 || strcmp(sname, bound) == 0 || strcmp(iname, bound) == 0)
        return 0;
    /* s = s + i (either order) */
    const Expr *sexpr = assign_s->as.assign.value;
    if (!sexpr || sexpr->kind != EXPR_BINARY || sexpr->as.binary.op != BINARY_ADD)
        return 0;
    int s_add_ok = (loop_expr_is_symbol(sexpr->as.binary.left, sname) && loop_expr_is_symbol(sexpr->as.binary.right, iname)) ||
                   (loop_expr_is_symbol(sexpr->as.binary.left, iname) && loop_expr_is_symbol(sexpr->as.binary.right, sname));
    if (!s_add_ok)
        return 0;
    /* i = i + 1 (either order) */
    const Expr *iexpr = assign_i->as.assign.value;
    if (!iexpr || iexpr->kind != EXPR_BINARY || iexpr->as.binary.op != BINARY_ADD)
        return 0;
    int i_add_ok = (loop_expr_is_symbol(iexpr->as.binary.left, iname) && expr_is_int_const_bits(iexpr->as.binary.right, 1)) ||
                   (expr_is_int_const_bits(iexpr->as.binary.left, 1) && loop_expr_is_symbol(iexpr->as.binary.right, iname));
    if (!i_add_ok)
        return 0;
    const LoopBinding *ib = loop_walk_find(walk, iname);
    const LoopBinding *sb = loop_walk_find(walk, sname);
    const LoopBinding *bb = loop_walk_find(walk, bound);
    if (!loop_binding_is_i64(ib) || !loop_binding_is_i64(sb) || !loop_binding_is_i64(bb))
        return 0;
    if (!ib->has_const || (ib->const_val != 0 && ib->const_val != 1))
        return 0;
    if (is_le && ib->const_val != 1)
        return 0;
    /* i referenced exactly in cond + both body assignments, and
     * neither i nor s is address-taken anywhere in the function;
     * the synthetic temp name must be unused. */
    size_t icount = 0;
    size_t scount = 0;
    size_t tcount = 0;
    int iaddr = 0;
    int saddr = 0;
    int taddr = 0;
    stmt_count_symbol_refs(walk->function_root, iname, &icount, &iaddr);
    stmt_count_symbol_refs(walk->function_root, sname, &scount, &saddr);
    stmt_count_symbol_refs(walk->function_root, "__noll_trips", &tcount, &taddr);
    if (icount != 3 || iaddr || saddr || tcount != 0)
        return 0;
    (void)scount;
    /* Build the closed-form replacement block via the parser. */
    char source[1024];
    int written;
    if (!is_le){
        written = snprintf(source, sizeof(source),
            "{ if (%s >= %lld) { let __noll_trips: i64 = %s - %lld; "
            "if (__noll_trips > 0) { "
            "if (__noll_trips %% 2 == 0) { %s = %s + __noll_trips * %lld + (__noll_trips / 2) * (__noll_trips - 1); } "
            "else { %s = %s + __noll_trips * %lld + __noll_trips * ((__noll_trips - 1) / 2); } } } }",
            bound, (long long)ib->const_val, bound, (long long)ib->const_val,
            sname, sname, (long long)ib->const_val,
            sname, sname, (long long)ib->const_val);
    } else {
        written = snprintf(source, sizeof(source),
            "{ if (%s >= 1) { let __noll_trips: i64 = %s - 1; "
            "if (__noll_trips %% 2 == 0) { %s = %s + (__noll_trips + 1) + (__noll_trips / 2) * (__noll_trips + 1); } "
            "else { %s = %s + (__noll_trips + 1) + __noll_trips * ((__noll_trips + 1) / 2); } } }",
            bound, bound, sname, sname, sname, sname);
    }
    if (written < 0 || (size_t)written >= sizeof(source))
        return 0;
    Lexer lexer;
    Parser parser;
    lexer_init(&lexer, source);
    parser_init(&parser, &lexer);
    Stmt *replacement = parser_parse_statement(&parser);
    if (!replacement || parser.current.kind != TOKEN_EOF){
        if (replacement)
            stmt_free(replacement);
        return 0;
    }
    if (is_le){
        /* Audit fix (Round 13): with bound == INT64_MAX the
         * original loop increments i past INT64_MAX, wraps to
         * INT64_MIN, and never terminates. The closed form
         * would terminate, changing observable behavior. Keep
         * the original loop behind a runtime guard for exactly
         * that bound; use the closed form otherwise, where
         * trips = bound - 1 <= INT64_MAX - 1 and trips + 1
         * cannot overflow. */
        char guard_source[512];
        int guard_written = snprintf(guard_source, sizeof(guard_source),
            "{ if (%s == 9223372036854775807) { } else { } }", bound);
        if (guard_written < 0 || (size_t)guard_written >= sizeof(guard_source)){
            stmt_free(replacement);
            return 0;
        }
        Lexer guard_lexer;
        Parser guard_parser;
        lexer_init(&guard_lexer, guard_source);
        parser_init(&guard_parser, &guard_lexer);
        Stmt *guard_block = parser_parse_statement(&guard_parser);
        if (!guard_block || guard_parser.current.kind != TOKEN_EOF ||
            guard_block->kind != STMT_BLOCK || guard_block->as.block.statement_count != 1 ||
            guard_block->as.block.statements[0]->kind != STMT_IF){
            if (guard_block)
                stmt_free(guard_block);
            stmt_free(replacement);
            return 0;
        }
        Stmt *guard_if = guard_block->as.block.statements[0];
        guard_if->as.if_statement.then_branch = stmt;
        guard_if->as.if_statement.else_branch = replacement;
        block->as.block.statements[index] = guard_block;
        return 1;
    }
    stmt_free(stmt);
    block->as.block.statements[index] = replacement;
    return 1;
}
static void loop_walk_stmt(LoopWalk *walk, Stmt *stmt);
static void loop_walk_block(LoopWalk *walk, Stmt *block){
    if (!block || block->kind != STMT_BLOCK)
        return;
    size_t saved = walk->count;
    for (size_t i = 0; i < block->as.block.statement_count; i++){
        Stmt *child = block->as.block.statements[i];
        if (!child)
            continue;
        if (child->kind == STMT_LET){
            int has_const = 0;
            int64_t const_val = 0;
            const Expr *init = child->as.let.initializer;
            if (init && init->kind == EXPR_NUMBER && noll_int_literal_is_integer(init->as.number.lexeme)){
                const_val = noll_parse_int_literal_bits(init->as.number.lexeme);
                has_const = 1;
            }
            loop_walk_push(walk, child->as.let.name, child->as.let.type, has_const, const_val);
        }
        if (child->kind == STMT_WHILE){
            if (!loop_reduce_while_in_block(walk, block, i))
                loop_walk_stmt(walk, child);
            continue;
        }
        loop_walk_stmt(walk, child);
    }
    walk->count = saved;
}
static void loop_walk_stmt(LoopWalk *walk, Stmt *stmt){
    if (!stmt || walk->oom)
        return;
    switch (stmt->kind){
    case STMT_BLOCK:
        loop_walk_block(walk, stmt);
        break;
    case STMT_FUNCTION: {
        size_t saved = walk->count;
        const Stmt *saved_root = walk->function_root;
        walk->function_root = stmt;
        for (size_t i = 0; i < stmt->as.function.parameter_count; i++){
            NollTypeRef ty = stmt->as.function.parameter_types ? stmt->as.function.parameter_types[i] : (NollTypeRef){0};
            loop_walk_push(walk, stmt->as.function.parameters[i], ty, 0, 0);
        }
        loop_walk_stmt(walk, stmt->as.function.body);
        walk->function_root = saved_root;
        walk->count = saved;
        break;
    }
    case STMT_IF:
        loop_walk_stmt(walk, stmt->as.if_statement.then_branch);
        if (stmt->as.if_statement.else_branch)
            loop_walk_stmt(walk, stmt->as.if_statement.else_branch);
        break;
    case STMT_WHILE:
        loop_walk_stmt(walk, stmt->as.while_statement.body);
        break;
    case STMT_FOR:
        loop_walk_stmt(walk, stmt->as.for_statement.init);
        loop_walk_stmt(walk, stmt->as.for_statement.step);
        loop_walk_stmt(walk, stmt->as.for_statement.body);
        break;
    default:
        break;
    }
}
static void ast_reduce_canonical_loops(Stmt *stmt){
    LoopWalk walk;
    memset(&walk, 0, sizeof(walk));
    walk.function_root = stmt;
    loop_walk_stmt(&walk, stmt);
    free(walk.items);
}

/* Proven affine recurrence recognition (Round 12):
 *   f(x) = 0            if x <= 0
 *   f(x) = f(x - 1) + 1 otherwise
 * with a single integer parameter and identical return type,
 * no other statements, calls, captures or side effects.
 * For integer x the recurrence evaluates to max(x, 0) exactly:
 * for x > 0 it recurses x times adding 1 (partial sums never
 * exceed x, so no i64 overflow), for x <= 0 it returns 0.
 * The only observable difference is resource exhaustion on
 * huge positive inputs (deep recursion in the original would
 * overflow the stack; the closed form returns the value).
 * On a match the body is replaced by an equivalent synthetic
 * "{ if (x <= 0) { return 0; } return x; }" parsed through the
 * ordinary frontend, so all downstream stages see plain code. */
static int expr_is_param_symbol(const Expr *expr, const char *name){
    return expr && expr->kind == EXPR_SYMBOL && expr->as.symbol.name &&
        strcmp(expr->as.symbol.name, name) == 0;
}
static int expr_is_int_const_bits(const Expr *expr, int64_t bits){
    return expr && expr->kind == EXPR_NUMBER && expr->as.number.lexeme &&
        noll_int_literal_is_integer(expr->as.number.lexeme) &&
        noll_parse_int_literal_bits(expr->as.number.lexeme) == bits;
}
static int stmt_is_return_const_bits(const Stmt *stmt, int64_t bits){
    if (!stmt || stmt->kind != STMT_RETURN)
        return 0;
    return expr_is_int_const_bits(stmt->as.return_statement.value, bits);
}
static int match_down_recurrence(const Stmt *stmt, Stmt **synthetic_out){
    *synthetic_out = NULL;
    const char *name = stmt->as.function.name;
    if (!name || !name[0] || stmt->as.function.parameter_count != 1 ||
        !stmt->as.function.parameter_types || !stmt->as.function.parameters ||
        !stmt->as.function.parameters[0])
        return 0;
    NollTypeRef param_ty = stmt->as.function.parameter_types[0];
    NollTypeRef return_ty = stmt->as.function.return_type;
    if (param_ty.kind != NOLL_TYPE_REF_SCALAR || return_ty.kind != NOLL_TYPE_REF_SCALAR ||
        !noll_type_is_integer(param_ty.scalar) || return_ty.scalar != param_ty.scalar)
        return 0;
    const Stmt *body = stmt->as.function.body;
    if (!body || body->kind != STMT_BLOCK || body->as.block.statement_count != 2)
        return 0;
    const char *param = stmt->as.function.parameters[0];
    const Stmt *s0 = body->as.block.statements[0];
    const Stmt *s1 = body->as.block.statements[1];
    if (!s0 || s0->kind != STMT_IF || s0->as.if_statement.else_branch || !s1 || s1->kind != STMT_RETURN)
        return 0;
    const Expr *cond = s0->as.if_statement.condition;
    int cond_ok = 0;
    if (cond && cond->kind == EXPR_BINARY){
        const Expr *left = cond->as.binary.left;
        const Expr *right = cond->as.binary.right;
        if ((cond->as.binary.op == BINARY_LE && expr_is_param_symbol(left, param) && expr_is_int_const_bits(right, 0)) ||
            (cond->as.binary.op == BINARY_LT && expr_is_param_symbol(left, param) && expr_is_int_const_bits(right, 1)) ||
            (cond->as.binary.op == BINARY_GE && expr_is_int_const_bits(left, 0) && expr_is_param_symbol(right, param)) ||
            (cond->as.binary.op == BINARY_GT && expr_is_int_const_bits(left, 1) && expr_is_param_symbol(right, param)))
            cond_ok = 1;
    }
    if (!cond_ok)
        return 0;
    const Stmt *then_stmt = s0->as.if_statement.then_branch;
    if (then_stmt && then_stmt->kind == STMT_BLOCK && then_stmt->as.block.statement_count == 1)
        then_stmt = then_stmt->as.block.statements[0];
    if (!stmt_is_return_const_bits(then_stmt, 0))
        return 0;
    const Expr *ret = s1->as.return_statement.value;
    if (!ret || ret->kind != EXPR_BINARY || ret->as.binary.op != BINARY_ADD)
        return 0;
    const Expr *call_expr = NULL;
    if (expr_is_int_const_bits(ret->as.binary.left, 1))
        call_expr = ret->as.binary.right;
    else if (expr_is_int_const_bits(ret->as.binary.right, 1))
        call_expr = ret->as.binary.left;
    if (!call_expr || call_expr->kind != EXPR_CALL ||
        !call_expr->as.call.name || strcmp(call_expr->as.call.name, name) != 0 ||
        call_expr->as.call.argument_count != 1)
        return 0;
    const Expr *arg = call_expr->as.call.arguments[0];
    if (!arg || arg->kind != EXPR_BINARY || arg->as.binary.op != BINARY_SUB ||
        !expr_is_param_symbol(arg->as.binary.left, param) ||
        !expr_is_int_const_bits(arg->as.binary.right, 1))
        return 0;
    size_t length = strlen(param) * 2 + 48;
    char *source = malloc(length);
    if (!source)
        return 0;
    snprintf(source, length, "{ if (%s <= 0) { return 0; } return %s; }", param, param);
    Lexer lexer;
    Parser parser;
    lexer_init(&lexer, source);
    parser_init(&parser, &lexer);
    Stmt *synthetic = parser_parse_statement(&parser);
    int ok = synthetic && parser.current.kind == TOKEN_EOF;
    free(source);
    if (!ok){
        if (synthetic)
            stmt_free(synthetic);
        return 0;
    }
    *synthetic_out = synthetic;
    return 1;
}

typedef struct {
    char *name;
    int id;
    int owner_function_id;
    int kind;
    int is_ptr;
    int ptr_kind;
    size_t array_length;
    int elem_kind;
    NollType scalar_type;
    NollType elem_scalar;
    NollTypeRef ref;
} VarBinding;
typedef struct Scope {
    VarBinding *bindings;
    size_t count;
    size_t capacity;
    int owner_function_id;
    struct Scope *parent;
} Scope;
typedef struct {
    char *name;
    int function_id;
    const Stmt *decl;
} FuncBinding;
typedef struct FScope {
    FuncBinding *bindings;
    size_t count;
    size_t capacity;
    struct FScope *parent;
} FScope;
typedef struct {
    const Stmt *stmt;
    size_t function_index;
} DeclEntry;
typedef struct {
    int next_function_id;
    char **extern_names;
    size_t extern_count;
    size_t extern_capacity;
} SharedState;

typedef struct {
    const Stmt *stmt;
    int block_depth;
    int loop_depth;
} DeferEntry;
typedef struct {
    IrModule *module;
    size_t function_index;
    int next_temp;
    unsigned char *temp_kinds;
    size_t temp_kinds_capacity;
    int return_kind;
    NollType return_scalar;
    NollTypeRef return_ref;
    int return_is_aggregate;
    int typed;
    int hidden_result_id;
    int next_agg;
    int next_label;
    int loop_break_labels[128];
    int loop_continue_labels[128];
    int loop_defer_base[128];
    int loop_depth;
    int block_depth;
    DeferEntry *defers;
    size_t defer_count;
    size_t defer_capacity;
    int next_variable_id;
    int result_temp;
    int function_id;
    IrCapture *captures;
    size_t capture_count;
    size_t capture_capacity;
    Scope *scope;
    FScope *fscope;
    SharedState *shared;
    const Stmt *cur_stmt;
    const Expr *cur_expr;
    size_t cur_line;
    size_t cur_column;
    DeclEntry *predeclared;
    size_t predeclared_count;
    size_t predeclared_capacity;
    IrLowerStatus status;
} Lowerer;
static char *copy_string(const char *text){
    if (!text)
        return NULL;
    size_t length = strlen(text);
    char *copy = malloc(length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, text, length + 1);
    return copy;
}
static void scope_free_chain(Scope *scope){
    while (scope){
        Scope *parent = scope->parent;
        for (size_t i = 0; i < scope->count; i++)
            free(scope->bindings[i].name);
        free(scope->bindings);
        free(scope);
        scope = parent;
    }
}
static void scope_enter(Lowerer *ctx){
    if (ctx->status != IR_LOWER_OK)
        return;
    Scope *scope = calloc(1, sizeof(*scope));
    if (!scope){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    scope->parent = ctx->scope;
    scope->owner_function_id = ctx->function_id;
    ctx->scope = scope;
}
static void scope_exit(Lowerer *ctx){
    Scope *scope = ctx->scope;
    if (!scope)
        return;
    ctx->scope = scope->parent;
    scope->parent = NULL;
    scope_free_chain(scope);
}
static int scope_resolve_kind(Lowerer *ctx, const char *name, int *kind_out){
    if (kind_out)
        *kind_out = 0;
    for (Scope *scope = ctx->scope; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->bindings[i].name, name) != 0)
                continue;
            VarBinding *binding = &scope->bindings[i];
            if (kind_out)
                *kind_out = binding->kind;
            if (binding->owner_function_id == ctx->function_id)
                return binding->id;
            for (size_t c = 0; c < ctx->capture_count; c++){
                if (ctx->captures[c].function_id == binding->owner_function_id && ctx->captures[c].variable_id == binding->id)
                    return ctx->captures[c].local_id;
            }
            if (ctx->next_variable_id == INT_MAX){
                ctx->status = IR_LOWER_OUT_OF_MEMORY;
                return -1;
            }
            if (ctx->capture_count == ctx->capture_capacity){
                size_t next_capacity = ctx->capture_capacity ? ctx->capture_capacity * 2 : 8;
                if (next_capacity < ctx->capture_capacity || next_capacity > SIZE_MAX / sizeof(*ctx->captures)){
                    ctx->status = IR_LOWER_OUT_OF_MEMORY;
                    return -1;
                }
                IrCapture *next = realloc(ctx->captures, next_capacity * sizeof(*next));
                if (!next){
                    ctx->status = IR_LOWER_OUT_OF_MEMORY;
                    return -1;
                }
                ctx->captures = next;
                ctx->capture_capacity = next_capacity;
            }
            int local_id = ctx->next_variable_id++;
            ctx->captures[ctx->capture_count].local_id = local_id;
            ctx->captures[ctx->capture_count].function_id = binding->owner_function_id;
            ctx->captures[ctx->capture_count].variable_id = binding->id;
            ctx->captures[ctx->capture_count].is_int = binding->kind == 1;
            ctx->captures[ctx->capture_count].is_bool = binding->kind == 2;
            ctx->capture_count++;
            return local_id;
        }
    }
    return -1;
}
static void declare_variable_kind(Lowerer *ctx, const char *name, int kind, int *id_out, int *created_out){
    *id_out = -1;
    *created_out = 0;
    if (ctx->status != IR_LOWER_OK)
        return;
    if (!ctx->scope){
        ctx->status = IR_LOWER_INVALID_AST;
        return;
    }
    for (size_t i = 0; i < ctx->scope->count; i++){
        if (strcmp(ctx->scope->bindings[i].name, name) == 0){
            ctx->scope->bindings[i].kind = kind;
            *id_out = ctx->scope->bindings[i].id;
            return;
        }
    }
    if (ctx->next_variable_id == INT_MAX){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    if (ctx->scope->count == ctx->scope->capacity){
        size_t next_capacity = ctx->scope->capacity ? ctx->scope->capacity * 2 : 8;
        if (next_capacity < ctx->scope->capacity || next_capacity > SIZE_MAX / sizeof(*ctx->scope->bindings)){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        VarBinding *next = realloc(ctx->scope->bindings, next_capacity * sizeof(*next));
        if (!next){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        ctx->scope->bindings = next;
        ctx->scope->capacity = next_capacity;
    }
    char *copy = copy_string(name);
    if (!copy){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    int id = ctx->next_variable_id++;
    ctx->scope->bindings[ctx->scope->count].name = copy;
    ctx->scope->bindings[ctx->scope->count].id = id;
    ctx->scope->bindings[ctx->scope->count].owner_function_id = ctx->function_id;
    ctx->scope->bindings[ctx->scope->count].kind = kind;
    ctx->scope->bindings[ctx->scope->count].is_ptr = 0;
    ctx->scope->bindings[ctx->scope->count].ptr_kind = 0;
    ctx->scope->bindings[ctx->scope->count].array_length = 0;
    ctx->scope->bindings[ctx->scope->count].elem_kind = 0;
    ctx->scope->bindings[ctx->scope->count].scalar_type = NOLL_TYPE_INVALID;
    ctx->scope->bindings[ctx->scope->count].ref = noll_type_ref_scalar(NOLL_TYPE_INVALID);
    ctx->scope->bindings[ctx->scope->count].elem_scalar = NOLL_TYPE_INVALID;
    ctx->scope->count++;
    *id_out = id;
    *created_out = 1;
}
static const VarBinding *scope_find_binding(Lowerer *ctx, const char *name){
    for (Scope *scope = ctx->scope; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->bindings[i].name, name) == 0)
                return &scope->bindings[i];
        }
    }
    return NULL;
}
static int type_kind_of(NollTypeRef type);
static void binding_apply_ref(VarBinding *binding, NollTypeRef ref){
    binding->is_ptr = 0;
    binding->ptr_kind = 0;
    binding->array_length = 0;
    binding->elem_kind = 0;
    if (ref.kind == NOLL_TYPE_REF_POINTER){
        binding->kind = 1;
        binding->is_ptr = 1;
        binding->ptr_kind = (ref.pointee_nominal < 0 && ref.scalar != NOLL_TYPE_BOOL && noll_type_size(ref.scalar) == 1)
            ? (noll_type_is_signed(ref.scalar) ? 3 : 4) : type_kind_of(noll_type_ref_scalar(ref.scalar));
    } else if (ref.kind == NOLL_TYPE_REF_ARRAY){
        binding->kind = type_kind_of(noll_type_ref_scalar(ref.scalar));
        binding->array_length = ref.array_length;
        binding->elem_kind = type_kind_of(noll_type_ref_scalar(ref.scalar));
    } else {
        binding->kind = type_kind_of(ref);
    }
    binding->ref = ref;
    binding->scalar_type = ref.kind == NOLL_TYPE_REF_SCALAR ? ref.scalar
        : (ref.kind == NOLL_TYPE_REF_NOMINAL && noll_types_nominal(ref.nominal_id) && noll_types_nominal(ref.nominal_id)->is_enum
            ? noll_types_nominal(ref.nominal_id)->underlying : NOLL_TYPE_INVALID);
    if (ref.kind == NOLL_TYPE_REF_NOMINAL && noll_types_nominal(ref.nominal_id) && noll_types_nominal(ref.nominal_id)->is_enum)
        binding->kind = type_kind_of(noll_type_ref_scalar(binding->scalar_type));
    binding->elem_scalar = ref.kind == NOLL_TYPE_REF_ARRAY ? ref.scalar : NOLL_TYPE_INVALID;
}
static void declare_variable_ref(Lowerer *ctx, const char *name, NollTypeRef ref, int *id_out, int *created_out){
    declare_variable_kind(ctx, name, type_kind_of(ref), id_out, created_out);
    if (ctx->status == IR_LOWER_OK && id_out && *id_out >= 0){
        for (size_t i = 0; i < ctx->scope->count; i++){
            if (ctx->scope->bindings[i].id == *id_out && strcmp(ctx->scope->bindings[i].name, name) == 0)
                binding_apply_ref(&ctx->scope->bindings[i], ref);
        }
    }
}
static void fscope_free_chain(FScope *scope){
    while (scope){
        FScope *parent = scope->parent;
        for (size_t i = 0; i < scope->count; i++)
            free(scope->bindings[i].name);
        free(scope->bindings);
        free(scope);
        scope = parent;
    }
}
static void fscope_enter(Lowerer *ctx){
    if (ctx->status != IR_LOWER_OK)
        return;
    FScope *scope = calloc(1, sizeof(*scope));
    if (!scope){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    scope->parent = ctx->fscope;
    ctx->fscope = scope;
}
static void fscope_exit(Lowerer *ctx){
    FScope *scope = ctx->fscope;
    if (!scope)
        return;
    ctx->fscope = scope->parent;
    scope->parent = NULL;
    fscope_free_chain(scope);
}
static int extern_index_for(Lowerer *ctx, const char *name){
    if (!ctx->shared || !name)
        return -1;
    for (size_t i = 0; i < ctx->shared->extern_count; i++){
        if (strcmp(ctx->shared->extern_names[i], name) == 0)
            return (int)i;
    }
    if (ctx->shared->extern_count == ctx->shared->extern_capacity){
        size_t next = ctx->shared->extern_capacity ? ctx->shared->extern_capacity * 2 : 8;
        char **items = realloc(ctx->shared->extern_names, next * sizeof(*items));
        if (!items)
            return -1;
        ctx->shared->extern_names = items;
        ctx->shared->extern_capacity = next;
    }
    char *copy = copy_string(name);
    if (!copy)
        return -1;
    ctx->shared->extern_names[ctx->shared->extern_count] = copy;
    return (int)ctx->shared->extern_count++;
}
static int fscope_resolve(const Lowerer *ctx, const char *name){
    for (FScope *scope = ctx->fscope; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->bindings[i].name, name) == 0)
                return scope->bindings[i].function_id;
        }
    }
    return -1;
}
static void fscope_declare_decl(Lowerer *ctx, const char *name, int function_id, const Stmt *decl){
    if (ctx->status != IR_LOWER_OK)
        return;
    if (!ctx->fscope){
        ctx->status = IR_LOWER_INVALID_AST;
        return;
    }
    for (size_t i = 0; i < ctx->fscope->count; i++){
        if (strcmp(ctx->fscope->bindings[i].name, name) == 0){
            ctx->fscope->bindings[i].function_id = function_id;
            ctx->fscope->bindings[i].decl = decl;
            return;
        }
    }
    if (ctx->fscope->count == ctx->fscope->capacity){
        size_t next_capacity = ctx->fscope->capacity ? ctx->fscope->capacity * 2 : 8;
        if (next_capacity < ctx->fscope->capacity || next_capacity > SIZE_MAX / sizeof(*ctx->fscope->bindings)){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        FuncBinding *next = realloc(ctx->fscope->bindings, next_capacity * sizeof(*next));
        if (!next){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        ctx->fscope->bindings = next;
        ctx->fscope->capacity = next_capacity;
    }
    char *copy = copy_string(name);
    if (!copy){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    ctx->fscope->bindings[ctx->fscope->count].name = copy;
    ctx->fscope->bindings[ctx->fscope->count].function_id = function_id;
    ctx->fscope->bindings[ctx->fscope->count].decl = decl;
    ctx->fscope->count++;
}
static const FuncBinding *fscope_lookup(Lowerer *ctx, const char *name){
    for (FScope *scope = ctx->fscope; scope; scope = scope->parent){
        for (size_t i = 0; i < scope->count; i++){
            if (strcmp(scope->bindings[i].name, name) == 0)
                return &scope->bindings[i];
        }
    }
    return NULL;
}
static int alloc_function_id(Lowerer *ctx){
    if (ctx->status != IR_LOWER_OK)
        return -1;
    if (!ctx->shared || ctx->shared->next_function_id == INT_MAX){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    return ctx->shared->next_function_id++;
}
static IrFunction *current_function(const Lowerer *ctx){
    return &ctx->module->functions[ctx->function_index];
}
static int new_temp(Lowerer *ctx){
    if (ctx->status != IR_LOWER_OK)
        return -1;
    if (ctx->next_temp == INT_MAX){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    int temp = ctx->next_temp++;
    if ((size_t)temp >= ctx->temp_kinds_capacity){
        size_t next_capacity = ctx->temp_kinds_capacity ? ctx->temp_kinds_capacity : 16;
        while (next_capacity <= (size_t)temp)
            next_capacity *= 2;
        unsigned char *kinds = realloc(ctx->temp_kinds, next_capacity);
        if (!kinds){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return -1;
        }
        memset(kinds + ctx->temp_kinds_capacity, 0, next_capacity - ctx->temp_kinds_capacity);
        ctx->temp_kinds = kinds;
        ctx->temp_kinds_capacity = next_capacity;
    }
    return temp;
}
static int temp_kind_of(const Lowerer *ctx, int temp){
    if (temp < 0 || (size_t)temp >= ctx->temp_kinds_capacity)
        return 0;
    return ctx->temp_kinds[temp];
}
static void temp_kind_set(Lowerer *ctx, int temp, int is_int){
    if (temp >= 0 && (size_t)temp < ctx->temp_kinds_capacity)
        ctx->temp_kinds[temp] = (unsigned char)(is_int < 0 ? 0 : is_int > 2 ? 1 : is_int);
}
static int new_label(Lowerer *ctx){
    if (ctx->status != IR_LOWER_OK)
        return -1;
    if (ctx->next_label == INT_MAX){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    return ctx->next_label++;
}
static void instruction_free(IrInstruction *instruction){
    if (!instruction)
        return;
    free(instruction->name);
    free(instruction->arguments);
    free(instruction);
}
static IrInstruction *make_instruction(IrOp op){
    IrInstruction *instruction = calloc(1, sizeof(*instruction));
    if (!instruction)
        return NULL;
    instruction->op = op;
    instruction->destination = -1;
    instruction->source1 = -1;
    instruction->source2 = -1;
    instruction->label = -1;
    instruction->variable_id = -1;
    return instruction;
}
static void emit(Lowerer *ctx, IrInstruction *instruction){
    if (!instruction){
        if (ctx->status == IR_LOWER_OK)
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    if (ctx->status != IR_LOWER_OK){
        instruction_free(instruction);
        return;
    }
    if (!instruction->line){
        instruction->line = ctx->cur_line;
        instruction->column = ctx->cur_column;
    }
    IrFunction *function = current_function(ctx);
    if (function->instruction_count == SIZE_MAX){
        instruction_free(instruction);
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    IrInstruction *items = realloc(function->instructions, (function->instruction_count + 1) * sizeof(*items));
    if (!items){
        instruction_free(instruction);
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    function->instructions = items;
    items[function->instruction_count++] = *instruction;
    free(instruction);
}
static IrLowerStatus add_function_with_id(IrModule *module, const char *name, char *const *parameters, size_t parameter_count, const int *parameter_ids, int function_id, int lexical_parent_id, size_t *index){
    if (!name || !name[0] || function_id < 0 || (parameter_count && !parameters))
        return IR_LOWER_INVALID_AST;
    if (module->function_count == SIZE_MAX)
        return IR_LOWER_OUT_OF_MEMORY;
    IrFunction *items = realloc(module->functions, (module->function_count + 1) * sizeof(*items));
    if (!items)
        return IR_LOWER_OUT_OF_MEMORY;
    module->functions = items;
    IrFunction *function = &items[module->function_count];
    memset(function, 0, sizeof(*function));
    function->id = function_id;
    function->lexical_parent_id = lexical_parent_id;
    function->name = copy_string(name);
    if (!function->name)
        return IR_LOWER_OUT_OF_MEMORY;
    if (parameter_count){
        function->parameters = calloc(parameter_count, sizeof(*function->parameters));
        if (!function->parameters){
            free(function->name);
            function->name = NULL;
            return IR_LOWER_OUT_OF_MEMORY;
        }
        function->parameter_count = parameter_count;
        if (parameter_ids){
            function->parameter_ids = malloc(parameter_count * sizeof(*function->parameter_ids));
            if (!function->parameter_ids){
                free(function->parameters);
                free(function->name);
                memset(function, 0, sizeof(*function));
                return IR_LOWER_OUT_OF_MEMORY;
            }
            memcpy(function->parameter_ids, parameter_ids, parameter_count * sizeof(*function->parameter_ids));
        }
        for (size_t i = 0; i < parameter_count; i++){
            function->parameters[i] = copy_string(parameters[i]);
            if (!function->parameters[i]){
                for (size_t j = 0; j < i; j++)
                    free(function->parameters[j]);
                free(function->parameters);
                free(function->parameter_ids);
                free(function->name);
                memset(function, 0, sizeof(*function));
                return IR_LOWER_OUT_OF_MEMORY;
            }
        }
    }
    *index = module->function_count;
    module->function_count++;
    return IR_LOWER_OK;
}
static void lower_expr(Lowerer *ctx, const Expr *expr, int *result);
static int expr_type_ref_of(Lowerer *ctx, const Expr *expr, NollTypeRef *out);
static int emit_load_mem(Lowerer *ctx, int address, int kind);
static int lower_copy_aggregate(Lowerer *ctx, int dst_address, int src_address, NollTypeRef ref);
static int lower_address_of(Lowerer *ctx, const Expr *expr);
static int ref_category_kind_ir(NollTypeRef ref);
static void emit_binding(Lowerer *ctx, IrOp op, const char *name, int variable_id, int source, size_t array_length);
static int lower_struct_init_into(Lowerer *ctx, int address, int nominal_id, const Expr *init);
static int emit_aggregate_return_copy(Lowerer *ctx, int value_address);
static int emit_int_binary(Lowerer *ctx, BinaryOp op, int left, int right);
static void emit_store_mem(Lowerer *ctx, int address, int value, int kind);
static void lower_stmt(Lowerer *ctx, const Stmt *stmt);
static void defer_push(Lowerer *ctx, const Stmt *stmt){
    if (!ctx || !stmt)
        return;
    if (ctx->defer_count == ctx->defer_capacity){
        size_t next = ctx->defer_capacity ? ctx->defer_capacity * 2 : 8;
        DeferEntry *items = realloc(ctx->defers, next * sizeof(*items));
        if (!items){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        ctx->defers = items;
        ctx->defer_capacity = next;
    }
    ctx->defers[ctx->defer_count].stmt = stmt;
    ctx->defers[ctx->defer_count].block_depth = ctx->block_depth;
    ctx->defers[ctx->defer_count].loop_depth = ctx->loop_depth;
    ctx->defer_count++;
}
static void defer_emit_down_to(Lowerer *ctx, size_t target_count){
    if (!ctx || ctx->defer_count <= target_count || ctx->status != IR_LOWER_OK)
        return;
    int saved_result = ctx->result_temp;
    int dummy = new_temp(ctx);
    if (dummy < 0)
        return;
    ctx->result_temp = dummy;
    for (size_t i = ctx->defer_count; i > target_count && ctx->status == IR_LOWER_OK; ){
        i--;
        lower_stmt(ctx, ctx->defers[i].stmt);
    }
    ctx->result_temp = saved_result;
}
static void finish_function(Lowerer *ctx);
static int lower_number_value(const Expr *expr, double *value){
    char *end = NULL;
    errno = 0;
    double number = strtod(expr->as.number.lexeme, &end);
    if (end == expr->as.number.lexeme || *end != '\0' || errno == ERANGE || !isfinite(number))
        return 0;
    *value = number;
    return 1;
}
static void emit_label(Lowerer *ctx, int label){
    IrInstruction *instruction = make_instruction(IR_LABEL);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    instruction->label = label;
    emit(ctx, instruction);
}
static void emit_jump(Lowerer *ctx, int label){
    IrInstruction *instruction = make_instruction(IR_JUMP);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    instruction->label = label;
    emit(ctx, instruction);
}
static void emit_branch(Lowerer *ctx, int source, int label){
    IrInstruction *instruction = make_instruction(IR_BRANCH);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    instruction->source1 = source;
    instruction->label = label;
    emit(ctx, instruction);
}
static int type_kind_of(NollTypeRef type){
    if (type.kind == NOLL_TYPE_REF_POINTER || type.kind == NOLL_TYPE_REF_ARRAY ||
        type.kind == NOLL_TYPE_REF_NOMINAL || type.kind == NOLL_TYPE_REF_FUNC)
        return 1;
    if (type.kind != NOLL_TYPE_REF_SCALAR)
        return 0;
    if (noll_type_is_integer(type.scalar))
        return 1;
    if (type.scalar == NOLL_TYPE_BOOL)
        return 2;
    return 0;
}
static void set_instr_kind(IrInstruction *instruction, int kind){
    /* Kinds 3/4 are byte memory operations: is_int with an
     * int_value byte marker (1 = signed load, 2 = unsigned load;
     * stores are identical). */
    instruction->is_int = kind == 1 || kind == 3 || kind == 4;
    instruction->is_bool = kind == 2;
    if (kind == 3)
        instruction->int_value = 1;
    else if (kind == 4)
        instruction->int_value = 2;
}
static void emit_const_kind(Lowerer *ctx, int destination, int kind){
    IrInstruction *instruction = make_instruction(IR_CONST);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    instruction->destination = destination;
    set_instr_kind(instruction, kind);
    instruction->int_value = 0;
    instruction->constant_value = 0.0;
    emit(ctx, instruction);
}
static int find_const_temp(Lowerer *ctx, int temp, int *kind_out, int64_t *int_value, double *float_value, int *exact_out){
    IrFunction *function = current_function(ctx);
    /* A temp defined on several paths (logical-operator results,
     * the result slot) has no single reaching constant: only fold
     * when this temp is defined exactly once in the function. */
    size_t definitions = 0;
    for (size_t i = 0; i < function->instruction_count; i++){
        const IrInstruction *candidate = &function->instructions[i];
        switch (candidate->op){
        case IR_CONST:
        case IR_MOV:
        case IR_LOAD:
        case IR_UNARY:
        case IR_BINARY:
        case IR_CALL:
        case IR_CAST:
        case IR_TRUNC32:
            if (candidate->destination == temp)
                definitions++;
            break;
        default:
            break;
        }
    }
    if (definitions != 1)
        return 0;
    for (size_t i = function->instruction_count; i > 0; i--){
        IrInstruction *instruction = &function->instructions[i - 1];
        if (instruction->op == IR_CONST && instruction->destination == temp){
            *kind_out = instruction->is_bool ? 2 : instruction->is_int ? 1 : 0;
            *int_value = instruction->int_value;
            *float_value = instruction->constant_value;
            if (exact_out)
                *exact_out = instruction->const_int_exact;
            return 1;
        }
    }
    return 0;
}
static int emit_cast_to(Lowerer *ctx, int source, int dest_kind){
    if (ctx->status != IR_LOWER_OK)
        return -1;
    int source_kind = temp_kind_of(ctx, source);
    if (source_kind == dest_kind)
        return source;
    int destination = new_temp(ctx);
    if (destination < 0)
        return -1;
    int const_kind = 0;
    int64_t const_int = 0;
    double const_float = 0.0;
    int const_exact = 0;
    if (find_const_temp(ctx, source, &const_kind, &const_int, &const_float, &const_exact) && const_kind == source_kind){
        IrInstruction *instruction = make_instruction(IR_CONST);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return -1;
        }
        instruction->destination = destination;
        set_instr_kind(instruction, dest_kind);
        if (dest_kind == 1){
            instruction->int_value = source_kind == 0 ? (const_exact ? const_int : (int64_t)const_float) : const_int;
            instruction->constant_value = (double)instruction->int_value;
        } else if (dest_kind == 2){
            instruction->int_value = source_kind == 0 ? (const_float != 0.0) : (const_int != 0);
            instruction->constant_value = (double)instruction->int_value;
        } else {
            instruction->constant_value = source_kind == 0 ? const_float : (double)const_int;
            instruction->int_value = (int64_t)instruction->constant_value;
        }
        temp_kind_set(ctx, destination, dest_kind);
        emit(ctx, instruction);
        return destination;
    }
    IrInstruction *instruction = make_instruction(IR_CAST);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    instruction->destination = destination;
    instruction->source1 = source;
    set_instr_kind(instruction, dest_kind);
    instruction->source_is_int = source_kind == 1;
    instruction->source_is_bool = source_kind == 2;
    temp_kind_set(ctx, destination, dest_kind);
    emit(ctx, instruction);
    if (ctx->status != IR_LOWER_OK)
        return -1;
    return destination;
}
static void lower_logical_expr(Lowerer *ctx, const Expr *expr, int *result){
    BinaryOp op = expr->as.binary.op;
    int left = -1;
    lower_expr(ctx, expr->as.binary.left, &left);
    if (ctx->status != IR_LOWER_OK)
        return;
    int destination = new_temp(ctx);
    if (destination < 0)
        return;
    temp_kind_set(ctx, destination, 2);
    int label_rhs = new_label(ctx);
    int label_short = new_label(ctx);
    int label_end = new_label(ctx);
    if (label_rhs < 0 || label_short < 0 || label_end < 0)
        return;
    if (op == BINARY_AND){
        emit_branch(ctx, left, label_rhs);
        emit_jump(ctx, label_short);
        emit_label(ctx, label_rhs);
        int right = -1;
        lower_expr(ctx, expr->as.binary.right, &right);
        if (ctx->status != IR_LOWER_OK)
            return;
        IrInstruction *instruction = make_instruction(IR_BINARY);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->destination = destination;
        instruction->source1 = emit_cast_to(ctx, left, temp_kind_of(ctx, destination));
        instruction->source2 = emit_cast_to(ctx, right, temp_kind_of(ctx, destination));
        instruction->binary_op = op;
        set_instr_kind(instruction, temp_kind_of(ctx, destination));
        emit(ctx, instruction);
        emit_jump(ctx, label_end);
        emit_label(ctx, label_short);
        {
            int64_t const_value = 0;
            IrInstruction *cinstr = make_instruction(IR_CONST);
            if (!cinstr){ ctx->status = IR_LOWER_OUT_OF_MEMORY; return; }
            cinstr->destination = destination;
            set_instr_kind(cinstr, temp_kind_of(ctx, destination));
            cinstr->int_value = const_value;
            cinstr->constant_value = 0.0;
            emit(ctx, cinstr);
        }
        emit_label(ctx, label_end);
    } else {
        emit_branch(ctx, left, label_short);
        emit_label(ctx, label_rhs);
        int right = -1;
        lower_expr(ctx, expr->as.binary.right, &right);
        if (ctx->status != IR_LOWER_OK)
            return;
        IrInstruction *instruction = make_instruction(IR_BINARY);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->destination = destination;
        instruction->source1 = emit_cast_to(ctx, left, temp_kind_of(ctx, destination));
        instruction->source2 = emit_cast_to(ctx, right, temp_kind_of(ctx, destination));
        instruction->binary_op = op;
        set_instr_kind(instruction, temp_kind_of(ctx, destination));
        emit(ctx, instruction);
        emit_jump(ctx, label_end);
        emit_label(ctx, label_short);
        {
            IrInstruction *cinstr = make_instruction(IR_CONST);
            if (!cinstr){ ctx->status = IR_LOWER_OUT_OF_MEMORY; return; }
            cinstr->destination = destination;
            set_instr_kind(cinstr, temp_kind_of(ctx, destination));
            cinstr->int_value = 1;
            cinstr->constant_value = 1.0;
            emit(ctx, cinstr);
        }
        emit_label(ctx, label_end);
    }
    if (ctx->status == IR_LOWER_OK)
        *result = destination;
}
static void init_result_temp(Lowerer *ctx){
    ctx->result_temp = new_temp(ctx);
    if (ctx->result_temp < 0)
        return;
    temp_kind_set(ctx, ctx->result_temp, ctx->return_kind);
    emit_const_kind(ctx, ctx->result_temp, ctx->return_kind);
}
static void emit_mov(Lowerer *ctx, int destination, int source){
    source = emit_cast_to(ctx, source, temp_kind_of(ctx, destination));
    if (ctx->status != IR_LOWER_OK || source < 0)
        return;
    IrInstruction *instruction = make_instruction(IR_MOV);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    instruction->destination = destination;
    instruction->source1 = source;
    set_instr_kind(instruction, temp_kind_of(ctx, destination));
    emit(ctx, instruction);
}
static int emit_wrap_to(Lowerer *ctx, int temp, NollType target);
static int emit_int_const(Lowerer *ctx, int64_t value);
static int ref_is_aggregate(NollTypeRef ref);
static int nominal_is_object_ref(NollTypeRef ref);
static size_t ref_byte_size(NollTypeRef ref);
static int expr_scalar_type(Lowerer *ctx, const Expr *expr, NollType *out);
static void lower_binary_expr(Lowerer *ctx, const Expr *expr, int *result){
    int left = -1;
    int right = -1;
    lower_expr(ctx, expr->as.binary.left, &left);
    if (ctx->status != IR_LOWER_OK)
        return;
    lower_expr(ctx, expr->as.binary.right, &right);
    if (ctx->status != IR_LOWER_OK)
        return;
    int destination = new_temp(ctx);
    if (destination < 0)
        return;
    int left_kind = temp_kind_of(ctx, left);
    int right_kind = temp_kind_of(ctx, right);
    int result_kind = 0;
    BinaryOp binary_op = expr->as.binary.op;
    if (binary_op == BINARY_MOD){
        /* Modulo is an integer operation in this language. */
        result_kind = 1;
        left = emit_cast_to(ctx, left, 1);
        right = emit_cast_to(ctx, right, 1);
    } else if (binary_op == BINARY_ADD || binary_op == BINARY_SUB || binary_op == BINARY_MUL ||
        binary_op == BINARY_DIV){
        result_kind = (left_kind == 1 || right_kind == 1) ? 1 : 0;
        left = emit_cast_to(ctx, left, result_kind);
        right = emit_cast_to(ctx, right, result_kind);
    } else if (binary_op == BINARY_POW){
        left = emit_cast_to(ctx, left, 0);
        right = emit_cast_to(ctx, right, 0);
    } else {
        /* Comparisons: operands share one kind (integer when either
         * side is integer, float when either side is float and
         * neither is integer); the result is bool in typed contexts
         * and the legacy float 0.0/1.0 otherwise. */
        int operand_kind = 0;
        if (left_kind == right_kind)
            operand_kind = left_kind;
        else if (left_kind == 1 || right_kind == 1)
            operand_kind = 1;
        left = emit_cast_to(ctx, left, operand_kind);
        right = emit_cast_to(ctx, right, operand_kind);
        result_kind = 2;
    }
    if (ctx->status != IR_LOWER_OK)
        return;
    temp_kind_set(ctx, destination, result_kind);
    IrInstruction *instruction = make_instruction(IR_BINARY);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    instruction->destination = destination;
    instruction->source1 = left;
    instruction->source2 = right;
    instruction->binary_op = binary_op;
    set_instr_kind(instruction, result_kind);
    emit(ctx, instruction);
    if (result_kind == 1){
        NollType result_scalar = NOLL_TYPE_INVALID;
        if (expr_scalar_type(ctx, expr, &result_scalar))
            destination = emit_wrap_to(ctx, destination, result_scalar);
    }
    *result = destination;
}
static int register_string(Lowerer *ctx, const char *bytes, size_t length){
    IrModule *module = ctx->module;
    for (size_t i = 0; i < module->string_count; i++){
        if (module->string_lengths[i] == length && (length == 0 || memcmp(module->strings[i], bytes, length) == 0))
            return (int)i;
    }
    char **strings = realloc(module->strings, (module->string_count + 1) * sizeof(*strings));
    size_t *lengths = realloc(module->string_lengths, (module->string_count + 1) * sizeof(*lengths));
    if (!strings || !lengths){
        free(strings ? strings : module->strings);
        free(lengths ? lengths : module->string_lengths);
        module->strings = strings;
        module->string_lengths = lengths;
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    module->strings = strings;
    module->string_lengths = lengths;
    char *copy = malloc(length ? length : 1);
    if (!copy){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    if (length)
        memcpy(copy, bytes, length);
    module->strings[module->string_count] = copy;
    module->string_lengths[module->string_count] = length;
    return (int)module->string_count++;
}
static NollTypeRef func_ref_of_binding(Lowerer *ctx, const char *name){
    (void)ctx;
    const FuncBinding *binding = fscope_lookup(ctx, name);
    if (!binding || !binding->decl)
        return noll_type_ref_scalar(NOLL_TYPE_INVALID);
    int signature_id = noll_types_func_register(
        binding->decl->as.function.parameter_types,
        binding->decl->as.function.parameter_count,
        binding->decl->as.function.return_type,
        binding->decl->kind == STMT_EXTERN);
    if (signature_id < 0)
        return noll_type_ref_scalar(NOLL_TYPE_INVALID);
    return noll_type_ref_func(signature_id);
}
static int emit_func_addr(Lowerer *ctx, const char *name){
    const FuncBinding *binding = fscope_lookup(ctx, name);
    if (!binding || !binding->decl)
        return -1;
    int is_extern = binding->decl->kind == STMT_EXTERN;
    int function_id = is_extern ? -2 : fscope_resolve(ctx, name);
    if (function_id == -1 && !is_extern){
        ctx->status = IR_LOWER_INVALID_AST;
        return -1;
    }
    int destination = new_temp(ctx);
    if (destination < 0)
        return -1;
    temp_kind_set(ctx, destination, 1);
    IrInstruction *instruction = make_instruction(IR_FUNC_ADDR);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    instruction->destination = destination;
    instruction->function_id = function_id;
    if (is_extern){
        int index = extern_index_for(ctx, name);
        if (index < 0){
            instruction_free(instruction);
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return -1;
        }
        instruction->int_value = -(int64_t)(index + 1);
    } else {
        instruction->int_value = (int64_t)(function_id + 1);
    }
    instruction->name = copy_string(name);
    if (!instruction->name){
        instruction_free(instruction);
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    set_instr_kind(instruction, 1);
    emit(ctx, instruction);
    return destination;
}
static void lower_call_expr(Lowerer *ctx, const Expr *expr, int *result){
    if (!expr->as.call.name || !expr->as.call.name[0] || (expr->as.call.argument_count && !expr->as.call.arguments)){
        ctx->status = IR_LOWER_INVALID_AST;
        return;
    }
    {
        int nominal_id = noll_types_find(expr->as.call.name, strlen(expr->as.call.name));
        const NollNominal *entry = nominal_id >= 0 ? noll_types_nominal(nominal_id) : NULL;
        const FuncBinding *existing = fscope_lookup(ctx, expr->as.call.name);
        if (entry && entry->is_enum && (!existing || !existing->decl || existing->decl->kind == STMT_EXTERN)){
            if (expr->as.call.argument_count != 1){
                ctx->status = IR_LOWER_INVALID_AST;
                return;
            }
            int argument = -1;
            lower_expr(ctx, expr->as.call.arguments[0], &argument);
            if (ctx->status != IR_LOWER_OK || argument < 0)
                return;
            argument = emit_cast_to(ctx, argument, 1);
            if (ctx->status != IR_LOWER_OK)
                return;
            argument = emit_wrap_to(ctx, argument, entry->underlying);
            if (ctx->status == IR_LOWER_OK)
                *result = argument;
            return;
        }
    }
    if (strcmp(expr->as.call.name, "ptr_add") == 0){
        if (expr->as.call.argument_count != 2){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        int base = -1;
        int offset = -1;
        lower_expr(ctx, expr->as.call.arguments[0], &base);
        if (ctx->status != IR_LOWER_OK || base < 0)
            return;
        lower_expr(ctx, expr->as.call.arguments[1], &offset);
        if (ctx->status != IR_LOWER_OK || offset < 0)
            return;
        base = emit_cast_to(ctx, base, 1);
        offset = emit_cast_to(ctx, offset, 1);
        if (ctx->status != IR_LOWER_OK)
            return;
        int summed = emit_int_binary(ctx, BINARY_ADD, base, offset);
        if (summed < 0)
            return;
        *result = summed;
        return;
    }
    const VarBinding *indirect_binding = scope_find_binding(ctx, expr->as.call.name);
    int indirect = indirect_binding && indirect_binding->ref.kind == NOLL_TYPE_REF_FUNC;
    const NollFuncSig *indirect_sig = indirect ? noll_types_func_signature(indirect_binding->ref.nominal_id) : NULL;
    if (indirect && !indirect_sig){
        ctx->status = IR_LOWER_INVALID_AST;
        return;
    }
    int target_function_id = -1;
    int is_extern_call = 0;
    if (indirect){
        is_extern_call = indirect_sig->is_extern;
        target_function_id = is_extern_call ? -4 : -3;
    } else if (!eval_is_builtin_function(expr->as.call.name)){
        const FuncBinding *binding = fscope_lookup(ctx, expr->as.call.name);
        if (binding && binding->decl && binding->decl->kind == STMT_EXTERN)
            is_extern_call = 1;
        target_function_id = fscope_resolve(ctx, expr->as.call.name);
        if (target_function_id < 0 && !is_extern_call){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        if (is_extern_call)
            target_function_id = -2;
    }
    size_t count = expr->as.call.argument_count;
    const FuncBinding *call_binding = fscope_lookup(ctx, expr->as.call.name);
    NollTypeRef call_return_ref = indirect ? indirect_sig->return_type
        : (call_binding && call_binding->decl
        ? call_binding->decl->as.function.return_type : noll_type_ref_scalar(NOLL_TYPE_INVALID));
    int return_is_agg = ref_is_aggregate(call_return_ref);
    int hidden_internal = return_is_agg && !is_extern_call && (target_function_id >= 0 || indirect);
    size_t hidden_offset = hidden_internal ? 1 : 0;
    int result_addr_temp = -1;
    int *arguments = NULL;
    if (count + hidden_offset > SIZE_MAX / sizeof(*arguments)){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    if (count + hidden_offset){
        arguments = calloc(count + hidden_offset, sizeof(*arguments));
        if (!arguments){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
    }
    if (hidden_internal){
        char synthetic[32];
        snprintf(synthetic, sizeof(synthetic), "%%ret%d", ctx->next_agg++);
        int result_var = -1;
        int created = 0;
        declare_variable_ref(ctx, synthetic, call_return_ref, &result_var, &created);
        if (ctx->status != IR_LOWER_OK){
            free(arguments);
            return;
        }
        int zero = emit_int_const(ctx, 0);
        if (zero < 0){
            free(arguments);
            return;
        }
        size_t units = (ref_byte_size(call_return_ref) + 7) / 8;
        if (!units)
            units = 1;
        emit_binding(ctx, IR_DECLARE, synthetic, result_var, zero, units);
        if (ctx->status != IR_LOWER_OK){
            free(arguments);
            return;
        }
        Expr symbol_view;
        memset(&symbol_view, 0, sizeof(symbol_view));
        symbol_view.kind = EXPR_SYMBOL;
        symbol_view.as.symbol.name = synthetic;
        result_addr_temp = lower_address_of(ctx, &symbol_view);
        if (result_addr_temp < 0){
            free(arguments);
            return;
        }
        arguments[0] = result_addr_temp;
    }
    int fp_temp = -1;
    if (indirect){
        Expr symbol_view;
        memset(&symbol_view, 0, sizeof(symbol_view));
        symbol_view.kind = EXPR_SYMBOL;
        symbol_view.as.symbol.name = expr->as.call.name;
        lower_expr(ctx, &symbol_view, &fp_temp);
        if (ctx->status != IR_LOWER_OK || fp_temp < 0){
            free(arguments);
            return;
        }
        fp_temp = emit_cast_to(ctx, fp_temp, 1);
        if (ctx->status != IR_LOWER_OK || fp_temp < 0){
            free(arguments);
            return;
        }
    }
    for (size_t i = 0; i < count; i++){
        NollTypeRef param_ref = indirect ? indirect_sig->parameters[i]
            : (call_binding && call_binding->decl && call_binding->decl->as.function.parameter_types
            ? call_binding->decl->as.function.parameter_types[i] : noll_type_ref_scalar(NOLL_TYPE_INVALID));
        if (ref_is_aggregate(param_ref)){
            if (expr->as.call.arguments[i]->kind == EXPR_STRUCT_INIT || expr->as.call.arguments[i]->kind == EXPR_VARIANT_CTOR ||
                (expr->as.call.arguments[i]->kind == EXPR_FIELD && param_ref.kind == NOLL_TYPE_REF_NOMINAL && noll_types_enum_tagged(param_ref.nominal_id)))
                lower_expr(ctx, expr->as.call.arguments[i], &arguments[i + hidden_offset]);
            else if (expr->as.call.arguments[i]->kind == EXPR_ARRAY_INIT && param_ref.kind == NOLL_TYPE_REF_ARRAY){
                char synthetic[32];
                snprintf(synthetic, sizeof(synthetic), "%%agg%d", ctx->next_agg++);
                int var_id = -1; int created = 0;
                declare_variable_ref(ctx, synthetic, param_ref, &var_id, &created);
                if (ctx->status != IR_LOWER_OK){ free(arguments); return; }
                int zero = emit_int_const(ctx, 0);
                if (zero < 0){ free(arguments); return; }
                size_t units = (ref_byte_size(param_ref) + 7) / 8; if (!units) units = 1;
                emit_binding(ctx, IR_DECLARE, synthetic, var_id, zero, units);
                if (ctx->status != IR_LOWER_OK){ free(arguments); return; }
                Expr sv; memset(&sv, 0, sizeof(sv)); sv.kind = EXPR_SYMBOL; sv.as.symbol.name = synthetic;
                int addr = lower_address_of(ctx, &sv);
                if (addr < 0){ free(arguments); return; }
                NollTypeRef elem_ref = param_ref.elem_nominal >= 0 ? noll_type_ref_nominal(param_ref.elem_nominal) : noll_type_ref_scalar(param_ref.scalar);
                int elem_kind = ref_category_kind_ir(elem_ref);
                const Expr *init = expr->as.call.arguments[i];
                for (size_t e = 0; e < init->as.array_init.element_count && ctx->status == IR_LOWER_OK; e++){
                    int element = -1;
                    lower_expr(ctx, init->as.array_init.elements[e], &element);
                    if (ctx->status != IR_LOWER_OK || element < 0) break;
                    element = emit_cast_to(ctx, element, elem_kind);
                    if (ctx->status != IR_LOWER_OK) break;
                    int off = emit_int_const(ctx, (int64_t)(e * 8));
                    if (off < 0) break;
                    int ea = emit_int_binary(ctx, BINARY_ADD, addr, off);
                    if (ea < 0) break;
                    emit_store_mem(ctx, ea, element, elem_kind);
                }
                if (ctx->status != IR_LOWER_OK){ free(arguments); return; }
                arguments[i + hidden_offset] = addr;
            }
            else
                arguments[i + hidden_offset] = lower_address_of(ctx, expr->as.call.arguments[i]);
        } else {
            lower_expr(ctx, expr->as.call.arguments[i], &arguments[i + hidden_offset]);
        }
        if (ctx->status != IR_LOWER_OK || arguments[i + hidden_offset] < 0){
            free(arguments);
            return;
        }
    }
    {
        static const struct { const char *name; int width; int is_unsigned; } trunc_conversions[] = {
            {"to_i8", 8, 0}, {"to_i16", 16, 0}, {"to_u8", 8, 1}, {"to_u16", 16, 1}, {"to_u32", 32, 1}, {"to_char", 8, 0}
        };
        for (size_t ci = 0; ci < sizeof(trunc_conversions) / sizeof(trunc_conversions[0]); ci++){
            if (strcmp(expr->as.call.name, trunc_conversions[ci].name) == 0){
                int converted = emit_cast_to(ctx, arguments[0], 1);
                free(arguments);
                if (ctx->status != IR_LOWER_OK)
                    return;
                int destination = new_temp(ctx);
                if (destination < 0)
                    return;
                temp_kind_set(ctx, destination, 1);
                IrInstruction *instruction = make_instruction(IR_TRUNC);
                if (!instruction){
                    ctx->status = IR_LOWER_OUT_OF_MEMORY;
                    return;
                }
                instruction->destination = destination;
                instruction->source1 = converted;
                instruction->int_value = trunc_conversions[ci].width | (trunc_conversions[ci].is_unsigned << 8);
                set_instr_kind(instruction, 1);
                emit(ctx, instruction);
                if (ctx->status == IR_LOWER_OK)
                    *result = destination;
                return;
            }
        }
        if (strcmp(expr->as.call.name, "to_u64") == 0){
            int converted = emit_cast_to(ctx, arguments[0], 1);
            free(arguments);
            if (ctx->status == IR_LOWER_OK)
                *result = converted;
            return;
        }
    }
    if (strcmp(expr->as.call.name, "to_i32") == 0){
        int converted = emit_cast_to(ctx, arguments[0], 1);
        free(arguments);
        if (ctx->status != IR_LOWER_OK)
            return;
        int destination = new_temp(ctx);
        if (destination < 0)
            return;
        temp_kind_set(ctx, destination, 1);
        IrInstruction *instruction = make_instruction(IR_TRUNC32);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->destination = destination;
        instruction->source1 = converted;
        set_instr_kind(instruction, 1);
        emit(ctx, instruction);
        if (ctx->status == IR_LOWER_OK)
            *result = destination;
        return;
    }
    if (strcmp(expr->as.call.name, "to_i64") == 0 || strcmp(expr->as.call.name, "to_f64") == 0){
        int converted = emit_cast_to(ctx, arguments[0], strcmp(expr->as.call.name, "to_i64") == 0);
        free(arguments);
        if (ctx->status == IR_LOWER_OK)
            *result = converted;
        return;
    }
    {
        const FuncBinding *binding = fscope_lookup(ctx, expr->as.call.name);
        for (size_t i = 0; i < count; i++){
            NollTypeRef pref = indirect ? indirect_sig->parameters[i]
                : (binding && binding->decl && binding->decl->as.function.parameter_types
                   ? binding->decl->as.function.parameter_types[i] : noll_type_ref_scalar(NOLL_TYPE_INVALID));
            int arg_is_int = type_kind_of(pref);
            if (strcmp(expr->as.call.name, "alloc") == 0 || strcmp(expr->as.call.name, "free") == 0)
                arg_is_int = 1;
            if (ref_is_aggregate(pref))
                continue;
            arguments[i + hidden_offset] = emit_cast_to(ctx, arguments[i + hidden_offset], arg_is_int);
            if (ctx->status != IR_LOWER_OK){
                free(arguments);
                return;
            }
            int wrap_extern = indirect ? indirect_sig->is_extern
                : (binding && binding->decl && binding->decl->kind == STMT_EXTERN);
            if (wrap_extern && pref.kind == NOLL_TYPE_REF_SCALAR)
                arguments[i + hidden_offset] = emit_wrap_to(ctx, arguments[i + hidden_offset], pref.scalar);
            if (ctx->status != IR_LOWER_OK){
                free(arguments);
                return;
            }
        }
    }
    int destination = new_temp(ctx);
    if (destination < 0){
        free(arguments);
        return;
    }
    {
        int dest_is_int = indirect ? type_kind_of(indirect_sig->return_type) : 0;
        if (strcmp(expr->as.call.name, "alloc") == 0)
            dest_is_int = 1;
        if (!indirect){
            const FuncBinding *binding = fscope_lookup(ctx, expr->as.call.name);
            if (binding && binding->decl)
                dest_is_int = type_kind_of(binding->decl->as.function.return_type);
        }
        temp_kind_set(ctx, destination, dest_is_int);
    }
    if (is_extern_call && return_is_agg){
        char synthetic[32];
        snprintf(synthetic, sizeof(synthetic), "%%ret%d", ctx->next_agg++);
        int result_var = -1;
        int created = 0;
        declare_variable_ref(ctx, synthetic, call_return_ref, &result_var, &created);
        if (ctx->status != IR_LOWER_OK){
            free(arguments);
            return;
        }
        int zero = emit_int_const(ctx, 0);
        if (zero < 0){
            free(arguments);
            return;
        }
        size_t units = (ref_byte_size(call_return_ref) + 7) / 8;
        if (!units)
            units = 1;
        emit_binding(ctx, IR_DECLARE, synthetic, result_var, zero, units);
        if (ctx->status != IR_LOWER_OK){
            free(arguments);
            return;
        }
        Expr symbol_view;
        memset(&symbol_view, 0, sizeof(symbol_view));
        symbol_view.kind = EXPR_SYMBOL;
        symbol_view.as.symbol.name = synthetic;
        result_addr_temp = lower_address_of(ctx, &symbol_view);
        if (result_addr_temp < 0){
            free(arguments);
            return;
        }
        destination = result_addr_temp;
    }
    IrInstruction *instruction = make_instruction(indirect ? IR_INDIRECT_CALL : IR_CALL);
    if (!instruction){
        free(arguments);
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    instruction->destination = destination;
    if (indirect)
        instruction->source1 = fp_temp;
    set_instr_kind(instruction, temp_kind_of(ctx, destination));
    instruction->function_id = target_function_id;
    instruction->name = copy_string(expr->as.call.name);
    instruction->arguments = arguments;
    instruction->argument_count = count + hidden_offset;
    if (is_extern_call && count){
        instruction->argument_sizes = calloc(count, sizeof(*instruction->argument_sizes));
        instruction->argument_classes = calloc(count * 2, sizeof(*instruction->argument_classes));
        if (!instruction->argument_sizes || !instruction->argument_classes){
            instruction_free(instruction);
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        if (indirect || (call_binding && call_binding->decl)){
            for (size_t i = 0; i < count; i++){
                NollTypeRef pref = indirect ? indirect_sig->parameters[i]
                    : (call_binding->decl->as.function.parameter_types
                       ? call_binding->decl->as.function.parameter_types[i] : noll_type_ref_scalar(NOLL_TYPE_INVALID));
                if (!ref_is_aggregate(pref))
                    continue;
                NollAggClass classification;
                NollTypeRef param_ref = pref;
                if (!noll_types_classify(param_ref, &classification)){
                    instruction_free(instruction);
                    ctx->status = IR_LOWER_INVALID_AST;
                    return;
                }
                instruction->argument_sizes[i] = ref_byte_size(param_ref);
                instruction->argument_classes[i * 2] = classification.memory ? NOLL_CLASS_MEMORY : classification.classes[0];
                instruction->argument_classes[i * 2 + 1] = classification.memory ? NOLL_CLASS_MEMORY : classification.classes[1];
            }
        }
        if (return_is_agg){
            NollAggClass classification;
            if (!noll_types_classify(call_return_ref, &classification)){
                instruction_free(instruction);
                ctx->status = IR_LOWER_INVALID_AST;
                return;
            }
            instruction->return_size = ref_byte_size(call_return_ref);
            instruction->return_classes[0] = classification.memory ? NOLL_CLASS_MEMORY : classification.classes[0];
            instruction->return_classes[1] = classification.memory ? NOLL_CLASS_MEMORY : classification.classes[1];
            instruction->return_memory = classification.memory;
        }
    }
    if (!instruction->name){
        instruction_free(instruction);
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    emit(ctx, instruction);
    if (hidden_internal){
        *result = result_addr_temp;
        return;
    }
    if (is_extern_call && return_is_agg){
        *result = result_addr_temp;
        return;
    }
    {
        NollType result_scalar = NOLL_TYPE_INVALID;
        if (expr_scalar_type(ctx, expr, &result_scalar))
            destination = emit_wrap_to(ctx, destination, result_scalar);
    }
    *result = destination;
}
static int emit_int_binary(Lowerer *ctx, BinaryOp op, int left, int right){
    int destination = new_temp(ctx);
    if (destination < 0)
        return -1;
    temp_kind_set(ctx, destination, 1);
    IrInstruction *instruction = make_instruction(IR_BINARY);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    instruction->destination = destination;
    instruction->source1 = left;
    instruction->source2 = right;
    instruction->binary_op = op;
    set_instr_kind(instruction, 1);
    emit(ctx, instruction);
    return destination;
}
static int emit_int_const(Lowerer *ctx, int64_t value){
    int destination = new_temp(ctx);
    if (destination < 0)
        return -1;
    temp_kind_set(ctx, destination, 1);
    IrInstruction *instruction = make_instruction(IR_CONST);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    instruction->destination = destination;
    set_instr_kind(instruction, 1);
    instruction->int_value = value;
    instruction->constant_value = (double)value;
    emit(ctx, instruction);
    return destination;
}
static int expr_pointee_kind(Lowerer *ctx, const Expr *expr, int *kind_out);
static int expr_element_kind(Lowerer *ctx, const Expr *expr, int *kind_out){
    if (!expr)
        return 0;
    if (expr->kind == EXPR_FIELD){
        NollTypeRef field_type;
        if (!expr_type_ref_of(ctx, expr, &field_type))
            return 0;
        if (field_type.kind == NOLL_TYPE_REF_ARRAY){
            *kind_out = ref_category_kind_ir(field_type.elem_nominal >= 0
                ? noll_type_ref_nominal(field_type.elem_nominal)
                : noll_type_ref_scalar(field_type.scalar));
            return 1;
        }
        if (field_type.kind == NOLL_TYPE_REF_POINTER){
            *kind_out = ref_category_kind_ir(field_type.pointee_nominal >= 0
                ? noll_type_ref_nominal(field_type.pointee_nominal)
                : noll_type_ref_scalar(field_type.scalar));
            return 1;
        }
        return 0;
    }
    if (expr->kind == EXPR_SYMBOL){
        const VarBinding *binding = scope_find_binding(ctx, expr->as.symbol.name);
        if (!binding)
            return 0;
        if (binding->array_length){
            *kind_out = binding->elem_kind;
            return 1;
        }
        if (binding->is_ptr){
            *kind_out = binding->ptr_kind;
            return 1;
        }
        return 0;
    }
    return expr_pointee_kind(ctx, expr, kind_out);
}
static int expr_pointee_kind(Lowerer *ctx, const Expr *expr, int *kind_out){
    if (!expr)
        return 0;
    switch (expr->kind){
    case EXPR_SYMBOL: {
        const VarBinding *binding = scope_find_binding(ctx, expr->as.symbol.name);
        if (binding && binding->is_ptr){
            *kind_out = binding->ptr_kind;
            return 1;
        }
        return 0;
    }
    case EXPR_CALL: {
        const FuncBinding *binding = fscope_lookup(ctx, expr->as.call.name);
        if (binding && binding->decl && binding->decl->as.function.return_type.kind == NOLL_TYPE_REF_POINTER){
            *kind_out = type_kind_of(noll_type_ref_scalar(binding->decl->as.function.return_type.scalar));
            return 1;
        }
        return 0;
    }
    case EXPR_UNARY:
        if (expr->as.unary.op == UNARY_ADDR){
            const Expr *operand = expr->as.unary.operand;
            if (operand->kind == EXPR_SYMBOL){
                const VarBinding *binding = scope_find_binding(ctx, operand->as.symbol.name);
                if (!binding)
                    return 0;
                *kind_out = binding->array_length ? binding->elem_kind : binding->kind;
                return 1;
            }
            if (operand->kind == EXPR_INDEX)
                return expr_element_kind(ctx, operand->as.index.base, kind_out);
            if (operand->kind == EXPR_UNARY && operand->as.unary.op == UNARY_DEREF)
                return expr_pointee_kind(ctx, operand->as.unary.operand, kind_out);
            return 0;
        }
        return 0;
    case EXPR_INDEX:
        return expr_element_kind(ctx, expr->as.index.base, kind_out);
    default:
        return 0;
    }
}
static void lower_expr(Lowerer *ctx, const Expr *expr, int *result);
static int lower_index_address(Lowerer *ctx, const Expr *base_expr, const Expr *index_expr, int *kind_out){
    int elem_kind = 0;
    if (!expr_element_kind(ctx, base_expr, &elem_kind)){
        ctx->status = IR_LOWER_INVALID_AST;
        return -1;
    }
    int base_temp = -1;
    const VarBinding *binding = base_expr->kind == EXPR_SYMBOL ? scope_find_binding(ctx, base_expr->as.symbol.name) : NULL;
    if (binding && binding->array_length){
        int var_kind = 0;
        int variable_id = scope_resolve_kind(ctx, base_expr->as.symbol.name, &var_kind);
        if (variable_id < 0)
            return -1;
        base_temp = new_temp(ctx);
        if (base_temp < 0)
            return -1;
        temp_kind_set(ctx, base_temp, 1);
        IrInstruction *instruction = make_instruction(IR_ADDR);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return -1;
        }
        instruction->destination = base_temp;
        instruction->variable_id = variable_id;
        instruction->name = copy_string(base_expr->as.symbol.name);
        if (!instruction->name){
            instruction_free(instruction);
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return -1;
        }
        set_instr_kind(instruction, 1);
        emit(ctx, instruction);
    } else if (base_expr->kind == EXPR_FIELD){
        NollTypeRef field_ref = noll_type_ref_scalar(NOLL_TYPE_INVALID);
        if (expr_type_ref_of(ctx, base_expr, &field_ref) && field_ref.kind == NOLL_TYPE_REF_POINTER){
            /* Pointer field: the base is the loaded pointer value,
             * not the field's own storage address. */
            lower_expr(ctx, base_expr, &base_temp);
            if (ctx->status != IR_LOWER_OK || base_temp < 0)
                return -1;
            base_temp = emit_cast_to(ctx, base_temp, 1);
            if (ctx->status != IR_LOWER_OK)
                return -1;
        } else {
            base_temp = lower_address_of(ctx, base_expr);
            if (base_temp < 0)
                return -1;
        }
    } else {
        lower_expr(ctx, base_expr, &base_temp);
        if (ctx->status != IR_LOWER_OK || base_temp < 0)
            return -1;
        base_temp = emit_cast_to(ctx, base_temp, 1);
        if (ctx->status != IR_LOWER_OK)
            return -1;
    }
    int index_temp = -1;
    lower_expr(ctx, index_expr, &index_temp);
    if (ctx->status != IR_LOWER_OK || index_temp < 0)
        return -1;
    index_temp = emit_cast_to(ctx, index_temp, 1);
    if (ctx->status != IR_LOWER_OK)
        return -1;
    int stride = 8;
    {
        NollTypeRef base_ref = noll_type_ref_scalar(NOLL_TYPE_INVALID);
        if (expr_type_ref_of(ctx, base_expr, &base_ref) && base_ref.kind == NOLL_TYPE_REF_POINTER &&
            base_ref.pointee_nominal < 0 && base_ref.scalar != NOLL_TYPE_BOOL && noll_type_size(base_ref.scalar) == 1)
            stride = 1;
    }
    int scale = emit_int_const(ctx, stride);
    if (scale < 0)
        return -1;
    int offset = emit_int_binary(ctx, BINARY_MUL, index_temp, scale);
    if (offset < 0)
        return -1;
    int address = emit_int_binary(ctx, BINARY_ADD, base_temp, offset);
    if (address >= 0 && kind_out)
        *kind_out = elem_kind;
    return address;
}
static void lower_expr(Lowerer *ctx, const Expr *expr, int *result){
    *result = -1;
    if (ctx->status != IR_LOWER_OK)
        return;
    if (!expr){
        ctx->status = IR_LOWER_INVALID_AST;
        return;
    }
    ctx->cur_expr = expr;
    ctx->cur_line = expr->line;
    ctx->cur_column = expr->column;
    switch (expr->kind){
    case EXPR_NUMBER: {
        double value = 0.0;
        if (!expr->as.number.lexeme || !lower_number_value(expr, &value)){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        int destination = new_temp(ctx);
        if (destination < 0)
            return;
        IrInstruction *instruction = make_instruction(IR_CONST);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->destination = destination;
        instruction->constant_value = value;
        /* Integer literals also carry their exact bits: the
         * double above (kept for the float dialect) rounds
         * 9223372036854775807 to 2^63, which must never be
         * converted back to int64_t. */
        if (noll_int_literal_is_integer(expr->as.number.lexeme)){
            instruction->int_value = noll_parse_int_literal_bits(expr->as.number.lexeme);
            instruction->const_int_exact = 1;
        }
        emit(ctx, instruction);
        *result = destination;
        return;
    }
    case EXPR_BOOL: {
        int destination = new_temp(ctx);
        if (destination < 0)
            return;
        temp_kind_set(ctx, destination, 2);
        IrInstruction *instruction = make_instruction(IR_CONST);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->destination = destination;
        set_instr_kind(instruction, 2);
        instruction->int_value = expr->as.boolean.value;
        instruction->constant_value = expr->as.boolean.value ? 1.0 : 0.0;
        emit(ctx, instruction);
        *result = destination;
        return;
    }
    case EXPR_CHAR: {
        int destination = new_temp(ctx);
        if (destination < 0)
            return;
        temp_kind_set(ctx, destination, 1);
        IrInstruction *instruction = make_instruction(IR_CONST);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->destination = destination;
        set_instr_kind(instruction, 1);
        instruction->int_value = (int64_t)(int8_t)expr->as.character.value;
        instruction->constant_value = (double)(int8_t)expr->as.character.value;
        emit(ctx, instruction);
        *result = destination;
        return;
    }
    case EXPR_STRING: {
        int index = register_string(ctx, expr->as.str.bytes, expr->as.str.length);
        if (index < 0)
            return;
        int destination = new_temp(ctx);
        if (destination < 0)
            return;
        temp_kind_set(ctx, destination, 1);
        IrInstruction *instruction = make_instruction(IR_STR_ADDR);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->destination = destination;
        instruction->int_value = index;
        set_instr_kind(instruction, 1);
        emit(ctx, instruction);
        *result = destination;
        return;
    }
    case EXPR_NULL: {
        int destination = new_temp(ctx);
        if (destination < 0)
            return;
        temp_kind_set(ctx, destination, 1);
        IrInstruction *instruction = make_instruction(IR_CONST);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->destination = destination;
        set_instr_kind(instruction, 1);
        instruction->int_value = 0;
        instruction->constant_value = 0.0;
        emit(ctx, instruction);
        *result = destination;
        return;
    }
    case EXPR_ARRAY_INIT:
        ctx->status = IR_LOWER_INVALID_AST;
        return;
    case EXPR_INDEX: {
        int kind = 0;
        int address = lower_index_address(ctx, expr->as.index.base, expr->as.index.index, &kind);
        if (address < 0)
            return;
        int destination = new_temp(ctx);
        if (destination < 0)
            return;
        temp_kind_set(ctx, destination, (kind == 3 || kind == 4) ? 1 : kind);
        IrInstruction *instruction = make_instruction(IR_LOAD_MEM);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->destination = destination;
        instruction->source1 = address;
        set_instr_kind(instruction, kind);
        emit(ctx, instruction);
        *result = destination;
        return;
    }
    case EXPR_FIELD: {
        /* Enum variant access has no variable binding. */
        if (expr->as.field.base->kind == EXPR_SYMBOL &&
            !scope_find_binding(ctx, expr->as.field.base->as.symbol.name)){
            int nominal_id = noll_types_find(expr->as.field.base->as.symbol.name, strlen(expr->as.field.base->as.symbol.name));
            const NollNominal *entry = nominal_id >= 0 ? noll_types_nominal(nominal_id) : NULL;
            if (entry && entry->is_enum){
                const NollField *variant = noll_types_field(nominal_id, expr->as.field.field, strlen(expr->as.field.field));
                if (!variant){
                    ctx->status = IR_LOWER_INVALID_AST;
                    return;
                }
                if (noll_types_enum_tagged(nominal_id)){
                    /* Tagged unit variant: materialize the object
                     * (tag only) like a zero-payload constructor. */
                    if (!noll_types_layout(nominal_id)){
                        ctx->status = IR_LOWER_INVALID_AST;
                        return;
                    }
                    entry = noll_types_nominal(nominal_id);
                    char synthetic[32];
                    snprintf(synthetic, sizeof(synthetic), "%%agg%d", ctx->next_agg++);
                    size_t units = (entry->size + 7) / 8;
                    if (!units)
                        units = 1;
                    int var_id = -1;
                    int created = 0;
                    declare_variable_ref(ctx, synthetic, noll_type_ref_nominal(nominal_id), &var_id, &created);
                    if (ctx->status != IR_LOWER_OK)
                        return;
                    int zero = emit_int_const(ctx, 0);
                    if (zero < 0)
                        return;
                    emit_binding(ctx, IR_DECLARE, synthetic, var_id, zero, units);
                    if (ctx->status != IR_LOWER_OK)
                        return;
                    Expr symbol_view;
                    memset(&symbol_view, 0, sizeof(symbol_view));
                    symbol_view.kind = EXPR_SYMBOL;
                    symbol_view.as.symbol.name = synthetic;
                    int address = lower_address_of(ctx, &symbol_view);
                    if (address < 0)
                        return;
                    int tag_const = emit_int_const(ctx, variant->discriminant);
                    if (tag_const < 0)
                        return;
                    emit_store_mem(ctx, address, tag_const, 1);
                    if (ctx->status != IR_LOWER_OK)
                        return;
                    *result = address;
                    return;
                }
                int constant = emit_int_const(ctx, variant->discriminant);
                if (constant < 0)
                    return;
                constant = emit_wrap_to(ctx, constant, entry->underlying);
                if (ctx->status != IR_LOWER_OK)
                    return;
                *result = constant;
                return;
            }
        }
        {
            NollTypeRef field_type;
            if (!expr_type_ref_of(ctx, expr, &field_type)){
                ctx->status = IR_LOWER_INVALID_AST;
                return;
            }
            if (nominal_is_object_ref(field_type)){
                int address = lower_address_of(ctx, expr);
                if (address < 0)
                    return;
                *result = address;
                return;
            }
            if (field_type.kind == NOLL_TYPE_REF_ARRAY){
                ctx->status = IR_LOWER_INVALID_AST;
                return;
            }
            int address = lower_address_of(ctx, expr);
            if (address < 0)
                return;
            int destination = emit_load_mem(ctx, address, ref_category_kind_ir(field_type));
            if (destination < 0)
                return;
            *result = destination;
            return;
        }
    }
    case EXPR_TRY: {
        NollTypeRef scrutinee_ref = noll_type_ref_scalar(NOLL_TYPE_INVALID);
        if (!expr_type_ref_of(ctx, expr->as.try_expr.operand, &scrutinee_ref) ||
            scrutinee_ref.kind != NOLL_TYPE_REF_NOMINAL || !noll_types_enum_tagged(scrutinee_ref.nominal_id) ||
            ctx->return_ref.kind != NOLL_TYPE_REF_NOMINAL){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        int nominal_id = scrutinee_ref.nominal_id;
        const NollNominal *entry = noll_types_nominal(nominal_id);
        const NollField *ok_variant = noll_types_field(nominal_id, "Ok", 2);
        const NollField *err_variant = noll_types_field(nominal_id, "Err", 3);
        int return_nominal = ctx->return_ref.nominal_id;
        const NollNominal *return_entry = noll_types_nominal(return_nominal);
        const NollField *return_err = return_entry ? noll_types_field(return_nominal, "Err", 3) : NULL;
        if (!entry || !ok_variant || !err_variant || ok_variant->payload_count != 1 ||
            err_variant->payload_count != 1 || !return_entry || !return_err || return_err->payload_count != 1 ||
            !noll_types_layout(return_nominal)){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        entry = noll_types_nominal(nominal_id);
        return_entry = noll_types_nominal(return_nominal);
        int base_address = -1;
        const Expr *operand = expr->as.try_expr.operand;
        if (operand->kind == EXPR_VARIANT_CTOR || operand->kind == EXPR_CALL){
            lower_expr(ctx, operand, &base_address);
            if (ctx->status != IR_LOWER_OK || base_address < 0)
                return;
            base_address = emit_cast_to(ctx, base_address, 1);
        } else {
            base_address = lower_address_of(ctx, operand);
            if (base_address < 0)
                return;
        }
        int disc_temp = emit_load_mem(ctx, base_address, 1);
        if (disc_temp < 0)
            return;
        size_t ok_index = (size_t)(ok_variant - entry->fields);
        size_t err_index = (size_t)(err_variant - entry->fields);
        int label_ok = new_label(ctx);
        int label_err = new_label(ctx);
        if (label_ok < 0 || label_err < 0)
            return;
        int disc_const = emit_int_const(ctx, ok_variant->discriminant);
        if (disc_const < 0)
            return;
        int not_ok = new_temp(ctx);
        if (not_ok < 0)
            return;
        temp_kind_set(ctx, not_ok, 2);
        {
            IrInstruction *cmp = make_instruction(IR_BINARY);
            if (!cmp){
                ctx->status = IR_LOWER_OUT_OF_MEMORY;
                return;
            }
            cmp->destination = not_ok;
            cmp->source1 = disc_temp;
            cmp->source2 = disc_const;
            cmp->binary_op = BINARY_NE;
            set_instr_kind(cmp, 2);
            emit(ctx, cmp);
        }
        emit_branch(ctx, not_ok, label_err);
        emit_jump(ctx, label_ok);
        emit_label(ctx, label_err);
        /* Err path: build the enclosing function's Err value and return it. */
        {
            char synthetic[32];
            snprintf(synthetic, sizeof(synthetic), "%%agg%d", ctx->next_agg++);
            size_t units = (return_entry->size + 7) / 8;
            if (!units)
                units = 1;
            int var_id = -1;
            int created = 0;
            declare_variable_ref(ctx, synthetic, ctx->return_ref, &var_id, &created);
            if (ctx->status != IR_LOWER_OK)
                return;
            int zero = emit_int_const(ctx, 0);
            if (zero < 0)
                return;
            emit_binding(ctx, IR_DECLARE, synthetic, var_id, zero, units);
            if (ctx->status != IR_LOWER_OK)
                return;
            Expr symbol_view;
            memset(&symbol_view, 0, sizeof(symbol_view));
            symbol_view.kind = EXPR_SYMBOL;
            symbol_view.as.symbol.name = synthetic;
            int out_address = lower_address_of(ctx, &symbol_view);
            if (out_address < 0)
                return;
            int tag_const = emit_int_const(ctx, return_err->discriminant);
            if (tag_const < 0)
                return;
            emit_store_mem(ctx, out_address, tag_const, 1);
            if (ctx->status != IR_LOWER_OK)
                return;
            size_t src_off = 0;
            size_t dst_off = 0;
            if (!noll_types_enum_payload_offset(nominal_id, err_index, 0, &src_off) ||
                !noll_types_enum_payload_offset(return_nominal, (size_t)(return_err - return_entry->fields), 0, &dst_off)){
                ctx->status = IR_LOWER_INVALID_AST;
                return;
            }
            int src_address = base_address;
            int dst_address = out_address;
            {
                int soff = emit_int_const(ctx, (int64_t)src_off);
                int doff = emit_int_const(ctx, (int64_t)dst_off);
                if (soff < 0 || doff < 0)
                    return;
                if (src_off){
                    src_address = emit_int_binary(ctx, BINARY_ADD, base_address, soff);
                    if (src_address < 0)
                        return;
                }
                if (dst_off){
                    dst_address = emit_int_binary(ctx, BINARY_ADD, out_address, doff);
                    if (dst_address < 0)
                        return;
                }
            }
            NollTypeRef src_payload = err_variant->payload_types[0];
            NollTypeRef dst_payload = return_err->payload_types[0];
            if (ref_is_aggregate(src_payload)){
                if (lower_copy_aggregate(ctx, dst_address, src_address, dst_payload) < 0)
                    return;
            } else {
                int kind = ref_category_kind_ir(src_payload);
                int loaded = emit_load_mem(ctx, src_address, kind);
                if (loaded < 0)
                    return;
                loaded = emit_cast_to(ctx, loaded, kind == 3 || kind == 4 ? 1 : kind);
                if (ctx->status != IR_LOWER_OK)
                    return;
                if (dst_payload.kind == NOLL_TYPE_REF_SCALAR)
                    loaded = emit_wrap_to(ctx, loaded, dst_payload.scalar);
                emit_store_mem(ctx, dst_address, loaded, ref_category_kind_ir(dst_payload));
                if (ctx->status != IR_LOWER_OK)
                    return;
            }
            if (emit_aggregate_return_copy(ctx, out_address) < 0)
                return;
            defer_emit_down_to(ctx, 0);
            if (ctx->status != IR_LOWER_OK)
                return;
            int zero_ret = emit_int_const(ctx, 0);
            if (zero_ret < 0)
                return;
            IrInstruction *instruction = make_instruction(IR_RETURN);
            if (!instruction){
                ctx->status = IR_LOWER_OUT_OF_MEMORY;
                return;
            }
            instruction->source1 = zero_ret;
            set_instr_kind(instruction, 1);
            emit(ctx, instruction);
        }
        emit_label(ctx, label_ok);
        {
            size_t poff = 0;
            if (!noll_types_enum_payload_offset(nominal_id, ok_index, 0, &poff)){
                ctx->status = IR_LOWER_INVALID_AST;
                return;
            }
            NollTypeRef payload = ok_variant->payload_types[0];
            int payload_address = base_address;
            if (poff){
                int offset = emit_int_const(ctx, (int64_t)poff);
                if (offset < 0)
                    return;
                payload_address = emit_int_binary(ctx, BINARY_ADD, base_address, offset);
                if (payload_address < 0)
                    return;
            }
            if (ref_is_aggregate(payload)){
                char synthetic[32];
                snprintf(synthetic, sizeof(synthetic), "%%agg%d", ctx->next_agg++);
                int var_id = -1;
                int created = 0;
                declare_variable_ref(ctx, synthetic, payload, &var_id, &created);
                if (ctx->status != IR_LOWER_OK)
                    return;
                int zero = emit_int_const(ctx, 0);
                if (zero < 0)
                    return;
                size_t punits = (ref_byte_size(payload) + 7) / 8;
                if (!punits)
                    punits = 1;
                emit_binding(ctx, IR_DECLARE, synthetic, var_id, zero, punits);
                if (ctx->status != IR_LOWER_OK)
                    return;
                Expr symbol_view;
                memset(&symbol_view, 0, sizeof(symbol_view));
                symbol_view.kind = EXPR_SYMBOL;
                symbol_view.as.symbol.name = synthetic;
                int dst_address = lower_address_of(ctx, &symbol_view);
                if (dst_address < 0)
                    return;
                if (lower_copy_aggregate(ctx, dst_address, payload_address, payload) < 0)
                    return;
                *result = dst_address;
                return;
            }
            int loaded = emit_load_mem(ctx, payload_address, ref_category_kind_ir(payload));
            if (loaded < 0)
                return;
            *result = loaded;
            return;
        }
    }
    case EXPR_VARIANT_CTOR: {
        const NollNominal *entry = noll_types_nominal(expr->as.variant_ctor.nominal_id);
        if (!entry || !entry->is_enum || !noll_types_layout(expr->as.variant_ctor.nominal_id)){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        const NollField *variant = noll_types_field(expr->as.variant_ctor.nominal_id,
            expr->as.variant_ctor.variant, strlen(expr->as.variant_ctor.variant));
        if (!variant){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        entry = noll_types_nominal(expr->as.variant_ctor.nominal_id);
        if (!noll_types_enum_tagged(expr->as.variant_ctor.nominal_id)){
            int destination = emit_int_const(ctx, variant->discriminant);
            if (destination < 0)
                return;
            *result = destination;
            return;
        }
        char synthetic[32];
        snprintf(synthetic, sizeof(synthetic), "%%agg%d", ctx->next_agg++);
        size_t units = (entry->size + 7) / 8;
        if (!units)
            units = 1;
        int variable_id = -1;
        int created = 0;
        declare_variable_ref(ctx, synthetic, noll_type_ref_nominal(expr->as.variant_ctor.nominal_id), &variable_id, &created);
        if (ctx->status != IR_LOWER_OK)
            return;
        int zero = emit_int_const(ctx, 0);
        if (zero < 0)
            return;
        emit_binding(ctx, IR_DECLARE, synthetic, variable_id, zero, units);
        if (ctx->status != IR_LOWER_OK)
            return;
        Expr symbol_view;
        memset(&symbol_view, 0, sizeof(symbol_view));
        symbol_view.kind = EXPR_SYMBOL;
        symbol_view.as.symbol.name = synthetic;
        int address = lower_address_of(ctx, &symbol_view);
        if (address < 0)
            return;
        int tag_const = emit_int_const(ctx, variant->discriminant);
        if (tag_const < 0)
            return;
        emit_store_mem(ctx, address, tag_const, 1);
        if (ctx->status != IR_LOWER_OK)
            return;
        size_t variant_index = (size_t)(variant - entry->fields);
        for (size_t i = 0; i < variant->payload_count; i++){
            NollTypeRef payload = variant->payload_types[i];
            size_t poff = 0;
            if (!noll_types_enum_payload_offset(expr->as.variant_ctor.nominal_id, variant_index, i, &poff)){
                ctx->status = IR_LOWER_INVALID_AST;
                return;
            }
            int payload_address = address;
            if (poff){
                int offset = emit_int_const(ctx, (int64_t)poff);
                if (offset < 0)
                    return;
                payload_address = emit_int_binary(ctx, BINARY_ADD, address, offset);
                if (payload_address < 0)
                    return;
            }
            const Expr *arg_expr = expr->as.variant_ctor.arguments[i];
            if (ref_is_aggregate(payload)){
                int src_address = -1;
                if (arg_expr->kind == EXPR_STRUCT_INIT || arg_expr->kind == EXPR_VARIANT_CTOR || arg_expr->kind == EXPR_CALL || arg_expr->kind == EXPR_ARRAY_INIT)
                    lower_expr(ctx, arg_expr, &src_address);
                else
                    src_address = lower_address_of(ctx, arg_expr);
                if (src_address < 0 || ctx->status != IR_LOWER_OK)
                    return;
                src_address = emit_cast_to(ctx, src_address, 1);
                if (lower_copy_aggregate(ctx, payload_address, src_address, payload) < 0)
                    return;
            } else {
                int value = -1;
                lower_expr(ctx, arg_expr, &value);
                if (ctx->status != IR_LOWER_OK || value < 0)
                    return;
                int kind = ref_category_kind_ir(payload);
                value = emit_cast_to(ctx, value, kind == 3 || kind == 4 ? 1 : kind);
                if (ctx->status != IR_LOWER_OK)
                    return;
                if (payload.kind == NOLL_TYPE_REF_SCALAR)
                    value = emit_wrap_to(ctx, value, payload.scalar);
                emit_store_mem(ctx, payload_address, value, kind);
                if (ctx->status != IR_LOWER_OK)
                    return;
            }
        }
        *result = address;
        return;
    }
    case EXPR_MATCH: {
        NollTypeRef scrutinee_ref = noll_type_ref_scalar(NOLL_TYPE_INVALID);
        if (!expr_type_ref_of(ctx, expr->as.match.scrutinee, &scrutinee_ref) ||
            scrutinee_ref.kind != NOLL_TYPE_REF_NOMINAL){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        int nominal_id = scrutinee_ref.nominal_id;
        const NollNominal *entry = noll_types_nominal(nominal_id);
        if (!entry || !entry->is_enum){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        int tagged = noll_types_enum_tagged(nominal_id);
        int disc_temp = -1;
        int base_address = -1;
        if (tagged){
            if (expr->as.match.scrutinee->kind == EXPR_VARIANT_CTOR || expr->as.match.scrutinee->kind == EXPR_CALL){
                lower_expr(ctx, expr->as.match.scrutinee, &base_address);
                if (ctx->status != IR_LOWER_OK || base_address < 0)
                    return;
                base_address = emit_cast_to(ctx, base_address, 1);
            } else {
                base_address = lower_address_of(ctx, expr->as.match.scrutinee);
                if (base_address < 0)
                    return;
            }
            disc_temp = emit_load_mem(ctx, base_address, 1);
            if (disc_temp < 0)
                return;
        } else {
            lower_expr(ctx, expr->as.match.scrutinee, &disc_temp);
            if (ctx->status != IR_LOWER_OK || disc_temp < 0)
                return;
            disc_temp = emit_cast_to(ctx, disc_temp, 1);
            if (ctx->status != IR_LOWER_OK)
                return;
        }
        int result_kind = 0;
        if (expr->as.match.arm_count){
            NollTypeRef arm_ref = noll_type_ref_scalar(NOLL_TYPE_INVALID);
            if (expr_type_ref_of(ctx, expr->as.match.arms[0].result, &arm_ref))
                result_kind = type_kind_of(arm_ref);
        }
        int label_exit = new_label(ctx);
        int *arm_labels = NULL;
        if (expr->as.match.arm_count){
            arm_labels = malloc(expr->as.match.arm_count * sizeof(*arm_labels));
            if (!arm_labels){
                ctx->status = IR_LOWER_OUT_OF_MEMORY;
                return;
            }
        }
        int wildcard_index = -1;
        for (size_t a = 0; a < expr->as.match.arm_count; a++){
            arm_labels[a] = new_label(ctx);
            if (arm_labels[a] < 0){
                free(arm_labels);
                return;
            }
            const MatchArm *arm = &expr->as.match.arms[a];
            if (arm->wildcard){
                wildcard_index = (int)a;
                continue;
            }
            const NollField *variant = noll_types_field(nominal_id, arm->variant, strlen(arm->variant));
            if (!variant){
                free(arm_labels);
                ctx->status = IR_LOWER_INVALID_AST;
                return;
            }
            int disc_const = emit_int_const(ctx, variant->discriminant);
            if (disc_const < 0){
                free(arm_labels);
                return;
            }
            int equal = new_temp(ctx);
            if (equal < 0){
                free(arm_labels);
                return;
            }
            temp_kind_set(ctx, equal, 2);
            {
                IrInstruction *cmp = make_instruction(IR_BINARY);
                if (!cmp){
                    free(arm_labels);
                    ctx->status = IR_LOWER_OUT_OF_MEMORY;
                    return;
                }
                cmp->destination = equal;
                cmp->source1 = disc_temp;
                cmp->source2 = disc_const;
                cmp->binary_op = BINARY_EQ;
                set_instr_kind(cmp, 2);
                emit(ctx, cmp);
            }
            emit_branch(ctx, equal, arm_labels[a]);
        }
        if (wildcard_index >= 0)
            emit_jump(ctx, arm_labels[wildcard_index]);
        else
            emit_jump(ctx, label_exit);
        for (size_t a = 0; a < expr->as.match.arm_count; a++){
            const MatchArm *arm = &expr->as.match.arms[a];
            emit_label(ctx, arm_labels[a]);
            scope_enter(ctx);
            if (ctx->status != IR_LOWER_OK){
                free(arm_labels);
                return;
            }
            if (tagged && !arm->wildcard){
                const NollField *variant = noll_types_field(nominal_id, arm->variant, strlen(arm->variant));
                size_t variant_index = variant ? (size_t)(variant - entry->fields) : 0;
                if (variant){
                    for (size_t b = 0; b < arm->binding_count; b++){
                        if (strcmp(arm->bindings[b], "_") == 0)
                            continue;
                        NollTypeRef payload = variant->payload_types[b];
                        size_t poff = 0;
                        if (!noll_types_enum_payload_offset(nominal_id, variant_index, b, &poff)){
                            scope_exit(ctx);
                            free(arm_labels);
                            ctx->status = IR_LOWER_INVALID_AST;
                            return;
                        }
                        int payload_address = base_address;
                        if (poff){
                            int offset = emit_int_const(ctx, (int64_t)poff);
                            if (offset < 0){
                                scope_exit(ctx);
                                free(arm_labels);
                                return;
                            }
                            payload_address = emit_int_binary(ctx, BINARY_ADD, base_address, offset);
                            if (payload_address < 0){
                                scope_exit(ctx);
                                free(arm_labels);
                                return;
                            }
                        }
                        int var_id = -1;
                        int created = 0;
                        declare_variable_ref(ctx, arm->bindings[b], payload, &var_id, &created);
                        if (ctx->status != IR_LOWER_OK){
                            scope_exit(ctx);
                            free(arm_labels);
                            return;
                        }
                        if (ref_is_aggregate(payload)){
                            int zero2 = emit_int_const(ctx, 0);
                            if (zero2 < 0){
                                scope_exit(ctx);
                                free(arm_labels);
                                return;
                            }
                            size_t punits = (ref_byte_size(payload) + 7) / 8;
                            if (!punits)
                                punits = 1;
                            emit_binding(ctx, IR_DECLARE, arm->bindings[b], var_id, zero2, punits);
                            Expr binding_view;
                            memset(&binding_view, 0, sizeof(binding_view));
                            binding_view.kind = EXPR_SYMBOL;
                            binding_view.as.symbol.name = arm->bindings[b];
                            int dst_address = lower_address_of(ctx, &binding_view);
                            if (dst_address < 0 || lower_copy_aggregate(ctx, dst_address, payload_address, payload) < 0){
                                scope_exit(ctx);
                                free(arm_labels);
                                return;
                            }
                        } else {
                            int kind = ref_category_kind_ir(payload);
                            int loaded = emit_load_mem(ctx, payload_address, kind);
                            if (loaded < 0){
                                scope_exit(ctx);
                                free(arm_labels);
                                return;
                            }
                            emit_binding(ctx, IR_DECLARE, arm->bindings[b], var_id, loaded, 0);
                        }
                        if (ctx->status != IR_LOWER_OK){
                            scope_exit(ctx);
                            free(arm_labels);
                            return;
                        }
                    }
                }
            }
            int arm_value = -1;
            lower_expr(ctx, arm->result, &arm_value);
            if (ctx->status == IR_LOWER_OK && arm_value >= 0){
                arm_value = emit_cast_to(ctx, arm_value, result_kind);
                if (ctx->status == IR_LOWER_OK)
                    emit_mov(ctx, ctx->result_temp, arm_value);
            }
            scope_exit(ctx);
            if (ctx->status != IR_LOWER_OK){
                free(arm_labels);
                return;
            }
            emit_jump(ctx, label_exit);
        }
        free(arm_labels);
        emit_label(ctx, label_exit);
        *result = ctx->result_temp;
        return;
    }
    case EXPR_STRUCT_INIT: {
        const NollNominal *entry = noll_types_nominal(expr->as.struct_init.nominal_id);
        if (!entry || entry->is_enum || !noll_types_layout(expr->as.struct_init.nominal_id)){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        char synthetic[32];
        snprintf(synthetic, sizeof(synthetic), "%%agg%d", ctx->next_agg++);
        size_t units = (entry->size + 7) / 8;
        if (!units)
            units = 1;
        int variable_id = -1;
        int created = 0;
        declare_variable_ref(ctx, synthetic, noll_type_ref_nominal(expr->as.struct_init.nominal_id), &variable_id, &created);
        if (ctx->status != IR_LOWER_OK)
            return;
        int zero = emit_int_const(ctx, 0);
        if (zero < 0)
            return;
        emit_binding(ctx, IR_DECLARE, synthetic, variable_id, zero, units);
        if (ctx->status != IR_LOWER_OK)
            return;
        Expr symbol_view;
        memset(&symbol_view, 0, sizeof(symbol_view));
        symbol_view.kind = EXPR_SYMBOL;
        symbol_view.as.symbol.name = synthetic;
        int address = lower_address_of(ctx, &symbol_view);
        if (address < 0)
            return;
        if (lower_struct_init_into(ctx, address, expr->as.struct_init.nominal_id, expr) < 0)
            return;
        *result = address;
        return;
    }
    case EXPR_SIZEOF: {
        size_t size = 0;
        size_t alignment = 0;
        if (!noll_type_ref_size_align(expr->as.type_size.type, &size, &alignment)){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        int64_t value = 0;
        if (expr->as.type_size.mode == 0)
            value = (int64_t)size;
        else if (expr->as.type_size.mode == 1)
            value = (int64_t)alignment;
        else {
            const NollField *field = noll_types_field(expr->as.type_size.type.nominal_id,
                expr->as.type_size.field_name, strlen(expr->as.type_size.field_name));
            if (!field){
                ctx->status = IR_LOWER_INVALID_AST;
                return;
            }
            value = (int64_t)field->offset;
        }
        int constant = emit_int_const(ctx, value);
        if (constant >= 0)
            *result = constant;
        return;
    }
    case EXPR_SYMBOL: {
        if (!expr->as.symbol.name || !expr->as.symbol.name[0]){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        if (!scope_find_binding(ctx, expr->as.symbol.name)){
            int addr_temp = emit_func_addr(ctx, expr->as.symbol.name);
            if (addr_temp >= 0){
                *result = addr_temp;
                return;
            }
            if (ctx->status != IR_LOWER_OK)
                return;
        }
        int symbol_is_int = 0;
        int variable_id = scope_resolve_kind(ctx, expr->as.symbol.name, &symbol_is_int);
        if (variable_id < 0){
            if (ctx->status == IR_LOWER_OK)
                ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        {
            const VarBinding *binding = scope_find_binding(ctx, expr->as.symbol.name);
            if (binding && (binding->array_length || nominal_is_object_ref(binding->ref))){
                int address = lower_address_of(ctx, expr);
                if (address < 0)
                    return;
                *result = address;
                return;
            }
        }
        int destination = new_temp(ctx);
        if (destination < 0)
            return;
        IrInstruction *instruction = make_instruction(IR_LOAD);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->destination = destination;
        instruction->variable_id = variable_id;
        set_instr_kind(instruction, symbol_is_int);
        temp_kind_set(ctx, destination, symbol_is_int);
        instruction->name = copy_string(expr->as.symbol.name);
        if (!instruction->name){
            instruction_free(instruction);
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        emit(ctx, instruction);
        *result = destination;
        return;
    }
    case EXPR_UNARY: {
        if (expr->as.unary.op == UNARY_ADDR){
            const Expr *target = expr->as.unary.operand;
            if (target->kind == EXPR_SYMBOL){
                int var_kind = 0;
                int variable_id = scope_resolve_kind(ctx, target->as.symbol.name, &var_kind);
                if (variable_id < 0)
                    return;
                int destination = new_temp(ctx);
                if (destination < 0)
                    return;
                temp_kind_set(ctx, destination, 1);
                IrInstruction *instruction = make_instruction(IR_ADDR);
                if (!instruction){
                    ctx->status = IR_LOWER_OUT_OF_MEMORY;
                    return;
                }
                instruction->destination = destination;
                instruction->variable_id = variable_id;
                instruction->name = copy_string(target->as.symbol.name);
                if (!instruction->name){
                    instruction_free(instruction);
                    ctx->status = IR_LOWER_OUT_OF_MEMORY;
                    return;
                }
                set_instr_kind(instruction, 1);
                emit(ctx, instruction);
                *result = destination;
                return;
            }
            if (target->kind == EXPR_INDEX){
                int kind = 0;
                int address = lower_index_address(ctx, target->as.index.base, target->as.index.index, &kind);
                if (address < 0)
                    return;
                *result = address;
                return;
            }
            if (target->kind == EXPR_FIELD){
                int address = lower_address_of(ctx, target);
                if (address < 0)
                    return;
                *result = address;
                return;
            }
            if (target->kind == EXPR_UNARY && target->as.unary.op == UNARY_DEREF){
                lower_expr(ctx, target->as.unary.operand, result);
                return;
            }
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        if (expr->as.unary.op == UNARY_DEREF){
            int kind = 0;
            if (!expr_pointee_kind(ctx, expr->as.unary.operand, &kind)){
                ctx->status = IR_LOWER_INVALID_AST;
                return;
            }
            int pointer_temp = -1;
            lower_expr(ctx, expr->as.unary.operand, &pointer_temp);
            if (ctx->status != IR_LOWER_OK)
                return;
            pointer_temp = emit_cast_to(ctx, pointer_temp, 1);
            if (ctx->status != IR_LOWER_OK)
                return;
            int destination = new_temp(ctx);
            if (destination < 0)
                return;
            temp_kind_set(ctx, destination, (kind == 3 || kind == 4) ? 1 : kind);
            IrInstruction *instruction = make_instruction(IR_LOAD_MEM);
            if (!instruction){
                ctx->status = IR_LOWER_OUT_OF_MEMORY;
                return;
            }
            instruction->destination = destination;
            instruction->source1 = pointer_temp;
            set_instr_kind(instruction, kind);
            emit(ctx, instruction);
            *result = destination;
            return;
        }
        int operand = -1;
        lower_expr(ctx, expr->as.unary.operand, &operand);
        if (ctx->status != IR_LOWER_OK)
            return;
        if (expr->as.unary.op == UNARY_POSITIVE){
            *result = operand;
            return;
        }
        if (expr->as.unary.op != UNARY_NEGATIVE && expr->as.unary.op != UNARY_NOT){
            ctx->status = IR_LOWER_UNSUPPORTED;
            return;
        }
        int destination = new_temp(ctx);
        if (destination < 0)
            return;
        IrInstruction *instruction = make_instruction(IR_UNARY);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        int unary_result_kind;
        if (expr->as.unary.op == UNARY_NOT){
            unary_result_kind = 2;
            operand = emit_cast_to(ctx, operand, unary_result_kind);
            if (ctx->status != IR_LOWER_OK)
                return;
        } else {
            unary_result_kind = temp_kind_of(ctx, operand);
            if (unary_result_kind == 2){
                operand = emit_cast_to(ctx, operand, 0);
                if (ctx->status != IR_LOWER_OK)
                    return;
                unary_result_kind = 0;
            }
            /* Fold negation of a constant exactly: negating the
             * double form would round-trip through 2^63 for large
             * integer literals (e.g. -(9223372036854775807) became
             * INT64_MIN). Wrapping unsigned negation of the exact
             * bits preserves float-dialect value via -const_float
             * (IEEE sign symmetry) and int value exactly. */
            {
                int const_kind = 0;
                int const_exact = 0;
                int64_t const_int = 0;
                double const_float = 0.0;
                if (find_const_temp(ctx, operand, &const_kind, &const_int, &const_float, &const_exact) &&
                    (const_kind == 1 || (const_kind == 0 && const_exact))){
                    int64_t negated = (int64_t)(0ULL - (uint64_t)const_int);
                    free(instruction);
                    IrInstruction *cinstr = make_instruction(IR_CONST);
                    if (!cinstr){
                        ctx->status = IR_LOWER_OUT_OF_MEMORY;
                        return;
                    }
                    cinstr->destination = destination;
                    set_instr_kind(cinstr, unary_result_kind);
                    temp_kind_set(ctx, destination, unary_result_kind);
                    cinstr->int_value = negated;
                    cinstr->const_int_exact = unary_result_kind == 0;
                    cinstr->constant_value = unary_result_kind == 1 ? (double)negated : -const_float;
                    emit(ctx, cinstr);
                    {
                        NollType operand_scalar = NOLL_TYPE_INVALID;
                        if (expr_scalar_type(ctx, expr->as.unary.operand, &operand_scalar))
                            destination = emit_wrap_to(ctx, destination, operand_scalar);
                    }
                    *result = destination;
                    return;
                }
            }
        }
        temp_kind_set(ctx, destination, unary_result_kind);
        instruction->destination = destination;
        instruction->source1 = operand;
        instruction->unary_op = expr->as.unary.op;
        set_instr_kind(instruction, temp_kind_of(ctx, destination));
        emit(ctx, instruction);
        if (expr->as.unary.op == UNARY_NEGATIVE){
            NollType operand_scalar = NOLL_TYPE_INVALID;
            if (expr_scalar_type(ctx, expr->as.unary.operand, &operand_scalar))
                destination = emit_wrap_to(ctx, destination, operand_scalar);
        }
        *result = destination;
        return;
    }
    case EXPR_BINARY:
        if (expr->as.binary.op == BINARY_AND || expr->as.binary.op == BINARY_OR)
            lower_logical_expr(ctx, expr, result);
        else
            lower_binary_expr(ctx, expr, result);
        return;
    case EXPR_CALL:
        lower_call_expr(ctx, expr, result);
        return;
    }
    ctx->status = IR_LOWER_UNSUPPORTED;
}
static void emit_store_mem(Lowerer *ctx, int address, int value_temp, int kind);
static int expr_type_ref_of(Lowerer *ctx, const Expr *expr, NollTypeRef *out){
    if (!expr)
        return 0;
    switch (expr->kind){
    case EXPR_NUMBER:
        *out = noll_type_ref_scalar(expr->as.number.lexeme && (strchr(expr->as.number.lexeme, '.') || strchr(expr->as.number.lexeme, 'e') || strchr(expr->as.number.lexeme, 'E')) ? NOLL_TYPE_F64 : NOLL_TYPE_I64);
        return 1;
    case EXPR_BOOL:
        *out = noll_type_ref_scalar(NOLL_TYPE_BOOL);
        return 1;
    case EXPR_VARIANT_CTOR:
        *out = noll_type_ref_nominal(expr->as.variant_ctor.nominal_id);
        return 1;
    case EXPR_MATCH:
        if (!expr->as.match.arm_count)
            return 0;
        return expr_type_ref_of(ctx, expr->as.match.arms[0].result, out);
    case EXPR_CHAR:
        *out = noll_type_ref_scalar(NOLL_TYPE_CHAR);
        return 1;
    case EXPR_STRING:
        *out = noll_type_ref_pointer(NOLL_TYPE_CHAR, 1);
        return 1;
    case EXPR_NULL:
        return 0;
    case EXPR_SYMBOL: {
        const VarBinding *binding = scope_find_binding(ctx, expr->as.symbol.name);
        if (!binding){
            NollTypeRef func_ref = func_ref_of_binding(ctx, expr->as.symbol.name);
            if (noll_type_ref_is_invalid(func_ref))
                return 0;
            *out = func_ref;
            return 1;
        }
        *out = binding->ref;
        return !noll_type_ref_is_invalid(*out);
    }
    case EXPR_FIELD: {
        if (expr->as.field.base->kind == EXPR_SYMBOL){
            const VarBinding *binding = scope_find_binding(ctx, expr->as.field.base->as.symbol.name);
            int nominal_id = -1;
            if (!binding){
                nominal_id = noll_types_find(expr->as.field.base->as.symbol.name, strlen(expr->as.field.base->as.symbol.name));
                const NollNominal *entry = nominal_id >= 0 ? noll_types_nominal(nominal_id) : NULL;
                if (entry && entry->is_enum){
                    *out = noll_type_ref_nominal(nominal_id);
                    return 1;
                }
            }
        }
        NollTypeRef base;
        if (!expr_type_ref_of(ctx, expr->as.field.base, &base))
            return 0;
        int nominal_id = -1;
        if (base.kind == NOLL_TYPE_REF_NOMINAL)
            nominal_id = base.nominal_id;
        else if (base.kind == NOLL_TYPE_REF_POINTER)
            nominal_id = base.pointee_nominal;
        if (nominal_id < 0)
            return 0;
        const NollField *field = noll_types_field(nominal_id, expr->as.field.field, strlen(expr->as.field.field));
        if (!field)
            return 0;
        *out = field->type;
        return 1;
    }
    case EXPR_INDEX: {
        NollTypeRef base;
        if (!expr_type_ref_of(ctx, expr->as.index.base, &base))
            return 0;
        if (base.kind == NOLL_TYPE_REF_ARRAY){
            *out = base.elem_nominal >= 0 ? noll_type_ref_nominal(base.elem_nominal) : noll_type_ref_scalar(base.scalar);
            return 1;
        }
        if (base.kind == NOLL_TYPE_REF_POINTER){
            *out = base.pointee_nominal >= 0 ? noll_type_ref_nominal(base.pointee_nominal) : noll_type_ref_scalar(base.scalar);
            return 1;
        }
        return 0;
    }
    case EXPR_UNARY:
        if (expr->as.unary.op == UNARY_DEREF){
            NollTypeRef pointer;
            if (!expr_type_ref_of(ctx, expr->as.unary.operand, &pointer))
                return 0;
            if (pointer.kind == NOLL_TYPE_REF_POINTER){
                *out = pointer.pointee_nominal >= 0 ? noll_type_ref_nominal(pointer.pointee_nominal) : noll_type_ref_scalar(pointer.scalar);
                return 1;
            }
            return 0;
        }
        if (expr->as.unary.op == UNARY_ADDR){
            NollTypeRef target;
            if (!expr_type_ref_of(ctx, expr->as.unary.operand, &target))
                return 0;
            if (target.kind == NOLL_TYPE_REF_ARRAY)
                *out = target.elem_nominal >= 0 ? noll_type_ref_pointer_nominal(target.elem_nominal, 0) : noll_type_ref_pointer(target.scalar, 0);
            else if (target.kind == NOLL_TYPE_REF_NOMINAL)
                *out = noll_type_ref_pointer_nominal(target.nominal_id, 0);
            else if (target.kind == NOLL_TYPE_REF_SCALAR)
                *out = noll_type_ref_pointer(target.scalar, 0);
            else
                return 0;
            return 1;
        }
        if (expr->as.unary.op == UNARY_NOT){
            *out = noll_type_ref_scalar(NOLL_TYPE_BOOL);
            return 1;
        }
        return expr_type_ref_of(ctx, expr->as.unary.operand, out);
    case EXPR_BINARY: {
        BinaryOp op = expr->as.binary.op;
        if (op == BINARY_EQ || op == BINARY_NE || op == BINARY_LT || op == BINARY_LE ||
            op == BINARY_GT || op == BINARY_GE || op == BINARY_AND || op == BINARY_OR){
            *out = noll_type_ref_scalar(NOLL_TYPE_BOOL);
            return 1;
        }
        NollTypeRef left;
        NollTypeRef right;
        int have_left = expr_type_ref_of(ctx, expr->as.binary.left, &left);
        int have_right = expr_type_ref_of(ctx, expr->as.binary.right, &right);
        if (have_left && left.kind == NOLL_TYPE_REF_SCALAR && left.scalar != NOLL_TYPE_I64 && left.scalar != NOLL_TYPE_F64 && left.scalar != NOLL_TYPE_BOOL){
            *out = left;
            return 1;
        }
        if (have_right && right.kind == NOLL_TYPE_REF_SCALAR && right.scalar != NOLL_TYPE_I64 && right.scalar != NOLL_TYPE_F64 && right.scalar != NOLL_TYPE_BOOL){
            *out = right;
            return 1;
        }
        if (have_left){
            *out = left;
            return 1;
        }
        if (have_right){
            *out = right;
            return 1;
        }
        return 0;
    }
    case EXPR_CALL: {
        if (strcmp(expr->as.call.name, "alloc") == 0){
            *out = noll_type_ref_pointer(NOLL_TYPE_U8, 0);
            return 1;
        }
        if (strcmp(expr->as.call.name, "free") == 0){
            *out = noll_type_ref_scalar(NOLL_TYPE_VOID);
            return 1;
        }
        const VarBinding *var_binding = scope_find_binding(ctx, expr->as.call.name);
        if (var_binding && var_binding->ref.kind == NOLL_TYPE_REF_FUNC){
            const NollFuncSig *sig = noll_types_func_signature(var_binding->ref.nominal_id);
            if (!sig)
                return 0;
            *out = sig->return_type;
            return !noll_type_ref_is_invalid(*out);
        }
        const FuncBinding *binding = fscope_lookup(ctx, expr->as.call.name);
        if (binding && binding->decl){
            *out = binding->decl->as.function.return_type;
            return !noll_type_ref_is_invalid(*out);
        }
        return 0;
    }
    case EXPR_STRUCT_INIT:
        *out = noll_type_ref_nominal(expr->as.struct_init.nominal_id);
        return 1;
    case EXPR_SIZEOF:
        *out = noll_type_ref_scalar(NOLL_TYPE_I64);
        return 1;
    default:
        return 0;
    }
}
static int emit_load_mem(Lowerer *ctx, int address, int kind){
    int destination = new_temp(ctx);
    if (destination < 0)
        return -1;
    temp_kind_set(ctx, destination, (kind == 3 || kind == 4) ? 1 : kind);
    IrInstruction *instruction = make_instruction(IR_LOAD_MEM);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    instruction->destination = destination;
    instruction->source1 = address;
    set_instr_kind(instruction, kind);
    emit(ctx, instruction);
    return destination;
}
static int lower_address_of(Lowerer *ctx, const Expr *expr);
static int ref_category_kind_ir(NollTypeRef ref){
    if (ref.kind == NOLL_TYPE_REF_SCALAR && ref.scalar != NOLL_TYPE_BOOL && noll_type_size(ref.scalar) == 1)
        return noll_type_is_signed(ref.scalar) ? 3 : 4;
    if (ref.kind == NOLL_TYPE_REF_SCALAR)
        return type_kind_of(ref);
    if (ref.kind == NOLL_TYPE_REF_NOMINAL){
        const NollNominal *entry = noll_types_nominal(ref.nominal_id);
        if (entry && entry->is_enum)
            return type_kind_of(noll_type_ref_scalar(entry->underlying));
        return 1;
    }
    return 1;
}
static int lower_struct_copy(Lowerer *ctx, int dst_address, int src_address, int nominal_id);
static int lower_copy_aggregate(Lowerer *ctx, int dst_address, int src_address, NollTypeRef ref);
static int lower_struct_init_into(Lowerer *ctx, int address, int nominal_id, const Expr *init);
static int lower_struct_copy(Lowerer *ctx, int dst_address, int src_address, int nominal_id){
    const NollNominal *entry = noll_types_nominal(nominal_id);
    if (!entry)
        return -1;
    if (entry->is_enum && noll_types_enum_tagged(nominal_id))
        return lower_copy_aggregate(ctx, dst_address, src_address, noll_type_ref_nominal(nominal_id));
    if (entry->is_enum)
        return -1;
    if (!noll_types_layout(nominal_id)){
        ctx->status = IR_LOWER_INVALID_AST;
        return -1;
    }
    for (size_t i = 0; i < entry->field_count; i++){
        const NollField *field = &entry->fields[i];
        int src_field = src_address;
        int dst_field = dst_address;
        if (field->offset){
            int offset = emit_int_const(ctx, (int64_t)field->offset);
            if (offset < 0)
                return -1;
            src_field = emit_int_binary(ctx, BINARY_ADD, src_address, offset);
            if (src_field < 0)
                return -1;
            dst_field = emit_int_binary(ctx, BINARY_ADD, dst_address, offset);
            if (dst_field < 0)
                return -1;
        }
        if (field->type.kind == NOLL_TYPE_REF_ARRAY){
            size_t elem_size = 0;
            size_t elem_align = 0;
            NollTypeRef elem_ref = field->type.elem_nominal >= 0
                ? noll_type_ref_nominal(field->type.elem_nominal)
                : noll_type_ref_scalar(field->type.scalar);
            if (!noll_type_ref_size_align(elem_ref, &elem_size, &elem_align) || elem_size != 8){
                ctx->status = IR_LOWER_UNSUPPORTED;
                return -1;
            }
            for (size_t e = 0; e < field->type.array_length; e++){
                int src_elem = src_field;
                int dst_elem = dst_field;
                if (e){
                    int offset = emit_int_const(ctx, (int64_t)(e * 8));
                    if (offset < 0)
                        return -1;
                    src_elem = emit_int_binary(ctx, BINARY_ADD, src_field, offset);
                    if (src_elem < 0)
                        return -1;
                    dst_elem = emit_int_binary(ctx, BINARY_ADD, dst_field, offset);
                    if (dst_elem < 0)
                        return -1;
                }
                if (elem_ref.kind == NOLL_TYPE_REF_NOMINAL){
                    if (lower_struct_copy(ctx, dst_elem, src_elem, elem_ref.nominal_id) < 0)
                        return -1;
                } else {
                    int loaded = emit_load_mem(ctx, src_elem, ref_category_kind_ir(elem_ref));
                    if (loaded < 0)
                        return -1;
                    emit_store_mem(ctx, dst_elem, loaded, ref_category_kind_ir(elem_ref));
                    if (ctx->status != IR_LOWER_OK)
                        return -1;
                }
            }
            continue;
        }
        if (nominal_is_object_ref(field->type)){
            if (lower_struct_copy(ctx, dst_field, src_field, field->type.nominal_id) < 0)
                return -1;
            continue;
        }
        {
            int loaded = emit_load_mem(ctx, src_field, ref_category_kind_ir(field->type));
            if (loaded < 0)
                return -1;
            emit_store_mem(ctx, dst_field, loaded, ref_category_kind_ir(field->type));
            if (ctx->status != IR_LOWER_OK)
                return -1;
        }
    }
    return dst_address;
}
static int lower_copy_aggregate(Lowerer *ctx, int dst_address, int src_address, NollTypeRef ref){
    if (ref.kind == NOLL_TYPE_REF_NOMINAL && noll_types_enum_tagged(ref.nominal_id)){
        /* Tagged enums copy as opaque word blocks (tag + payload). */
        size_t units = (ref_byte_size(ref) + 7) / 8;
        for (size_t i = 0; i < units; i++){
            int src_elem = src_address;
            int dst_elem = dst_address;
            if (i){
                int offset = emit_int_const(ctx, (int64_t)(i * 8));
                if (offset < 0)
                    return -1;
                src_elem = emit_int_binary(ctx, BINARY_ADD, src_address, offset);
                if (src_elem < 0)
                    return -1;
                dst_elem = emit_int_binary(ctx, BINARY_ADD, dst_address, offset);
                if (dst_elem < 0)
                    return -1;
            }
            int loaded = emit_load_mem(ctx, src_elem, 1);
            if (loaded < 0)
                return -1;
            emit_store_mem(ctx, dst_elem, loaded, 1);
            if (ctx->status != IR_LOWER_OK)
                return -1;
        }
        return dst_address;
    }
    if (ref.kind == NOLL_TYPE_REF_NOMINAL)
        return lower_struct_copy(ctx, dst_address, src_address, ref.nominal_id);
    if (ref.kind == NOLL_TYPE_REF_ARRAY){
        NollTypeRef elem_ref = ref.elem_nominal >= 0
            ? noll_type_ref_nominal(ref.elem_nominal)
            : noll_type_ref_scalar(ref.scalar);
        for (size_t i = 0; i < ref.array_length; i++){
            int src_elem = src_address;
            int dst_elem = dst_address;
            if (i){
                int offset = emit_int_const(ctx, (int64_t)(i * 8));
                if (offset < 0)
                    return -1;
                src_elem = emit_int_binary(ctx, BINARY_ADD, src_address, offset);
                if (src_elem < 0)
                    return -1;
                dst_elem = emit_int_binary(ctx, BINARY_ADD, dst_address, offset);
                if (dst_elem < 0)
                    return -1;
            }
            if (nominal_is_object_ref(elem_ref)){
                if (lower_struct_copy(ctx, dst_elem, src_elem, elem_ref.nominal_id) < 0)
                    return -1;
            } else {
                int loaded = emit_load_mem(ctx, src_elem, ref_category_kind_ir(elem_ref));
                if (loaded < 0)
                    return -1;
                emit_store_mem(ctx, dst_elem, loaded, ref_category_kind_ir(elem_ref));
                if (ctx->status != IR_LOWER_OK)
                    return -1;
            }
        }
        return dst_address;
    }
    ctx->status = IR_LOWER_INVALID_AST;
    return -1;
}
static int ref_is_aggregate(NollTypeRef ref){
    if (ref.kind == NOLL_TYPE_REF_ARRAY)
        return 1;
    if (ref.kind == NOLL_TYPE_REF_NOMINAL){
        const NollNominal *entry = noll_types_nominal(ref.nominal_id);
        if (!entry)
            return 0;
        return !entry->is_enum || noll_types_enum_tagged(ref.nominal_id);
    }
    return 0;
}
static int nominal_is_object_ref(NollTypeRef ref){
    if (ref.kind != NOLL_TYPE_REF_NOMINAL)
        return 0;
    const NollNominal *entry = noll_types_nominal(ref.nominal_id);
    return entry && (!entry->is_enum || noll_types_enum_tagged(ref.nominal_id));
}
static size_t ref_byte_size(NollTypeRef ref){
    size_t size = 0;
    size_t alignment = 0;
    if (!noll_type_ref_size_align(ref, &size, &alignment))
        return 0;
    return size;
}
static int lower_struct_init_into(Lowerer *ctx, int address, int nominal_id, const Expr *init){
    const NollNominal *entry = noll_types_nominal(nominal_id);
    if (!entry || (entry->is_enum && !noll_types_enum_tagged(nominal_id))){
        ctx->status = IR_LOWER_INVALID_AST;
        return -1;
    }
    if (init->kind != EXPR_STRUCT_INIT){
        int src_address = -1;
        if (init->kind == EXPR_SYMBOL){
            src_address = lower_address_of(ctx, init);
        } else {
            lower_expr(ctx, init, &src_address);
            if (ctx->status == IR_LOWER_OK && src_address >= 0)
                src_address = emit_cast_to(ctx, src_address, 1);
        }
        if (src_address < 0)
            return -1;
        return lower_struct_copy(ctx, address, src_address, nominal_id);
    }
    if (init->kind != EXPR_STRUCT_INIT){
        ctx->status = IR_LOWER_INVALID_AST;
        return -1;
    }
    for (size_t i = 0; i < init->as.struct_init.field_count; i++){
        const NollField *field = noll_types_field(nominal_id, init->as.struct_init.field_names[i], strlen(init->as.struct_init.field_names[i]));
        if (!field){
            ctx->status = IR_LOWER_INVALID_AST;
            return -1;
        }
        int field_address = address;
        if (field->offset){
            int offset = emit_int_const(ctx, (int64_t)field->offset);
            if (offset < 0)
                return -1;
            field_address = emit_int_binary(ctx, BINARY_ADD, address, offset);
            if (field_address < 0)
                return -1;
        }
        const Expr *value_expr = init->as.struct_init.values[i];
        if (field->type.kind == NOLL_TYPE_REF_ARRAY && value_expr->kind == EXPR_ARRAY_INIT){
            int elem_kind = ref_category_kind_ir(field->type.elem_nominal >= 0
                ? noll_type_ref_nominal(field->type.elem_nominal)
                : noll_type_ref_scalar(field->type.scalar));
            for (size_t e = 0; e < value_expr->as.array_init.element_count; e++){
                int element = -1;
                lower_expr(ctx, value_expr->as.array_init.elements[e], &element);
                if (ctx->status != IR_LOWER_OK || element < 0)
                    return -1;
                element = emit_cast_to(ctx, element, elem_kind);
                if (field->type.elem_nominal < 0)
                    element = emit_wrap_to(ctx, element, field->type.scalar);
                if (ctx->status != IR_LOWER_OK)
                    return -1;
                int elem_address = field_address;
                if (e){
                    int offset = emit_int_const(ctx, (int64_t)(e * 8));
                    if (offset < 0)
                        return -1;
                    elem_address = emit_int_binary(ctx, BINARY_ADD, field_address, offset);
                    if (elem_address < 0)
                        return -1;
                }
                emit_store_mem(ctx, elem_address, element, elem_kind);
                if (ctx->status != IR_LOWER_OK)
                    return -1;
            }
            continue;
        }
        if (nominal_is_object_ref(field->type)){
            if (lower_struct_init_into(ctx, field_address, field->type.nominal_id, value_expr) < 0)
                return -1;
            continue;
        }
        int value = -1;
        lower_expr(ctx, value_expr, &value);
        if (ctx->status != IR_LOWER_OK || value < 0)
            return -1;
        value = emit_cast_to(ctx, value, ref_category_kind_ir(field->type));
        if (field->type.kind == NOLL_TYPE_REF_SCALAR)
            value = emit_wrap_to(ctx, value, field->type.scalar);
        else if (field->type.kind == NOLL_TYPE_REF_NOMINAL)
            value = emit_wrap_to(ctx, value, noll_types_nominal(field->type.nominal_id)->underlying);
        if (ctx->status != IR_LOWER_OK)
            return -1;
        emit_store_mem(ctx, field_address, value, ref_category_kind_ir(field->type));
        if (ctx->status != IR_LOWER_OK)
            return -1;
    }
    return address;
}
static int lower_address_of(Lowerer *ctx, const Expr *expr){
    if (!expr){
        ctx->status = IR_LOWER_INVALID_AST;
        return -1;
    }
    switch (expr->kind){
    case EXPR_SYMBOL: {
        int var_kind = 0;
        int variable_id = scope_resolve_kind(ctx, expr->as.symbol.name, &var_kind);
        if (variable_id < 0)
            return -1;
        int destination = new_temp(ctx);
        if (destination < 0)
            return -1;
        temp_kind_set(ctx, destination, 1);
        IrInstruction *instruction = make_instruction(IR_ADDR);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return -1;
        }
        instruction->destination = destination;
        instruction->variable_id = variable_id;
        instruction->name = copy_string(expr->as.symbol.name);
        if (!instruction->name){
            instruction_free(instruction);
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return -1;
        }
        set_instr_kind(instruction, 1);
        emit(ctx, instruction);
        return destination;
    }
    case EXPR_FIELD: {
        NollTypeRef base_type;
        if (!expr_type_ref_of(ctx, expr->as.field.base, &base_type)){
            ctx->status = IR_LOWER_INVALID_AST;
            return -1;
        }
        int base_address = -1;
        int nominal_id = -1;
        if (base_type.kind == NOLL_TYPE_REF_POINTER && base_type.pointee_nominal >= 0){
            int pointer_temp = -1;
            lower_expr(ctx, expr->as.field.base, &pointer_temp);
            if (ctx->status != IR_LOWER_OK || pointer_temp < 0)
                return -1;
            base_address = emit_cast_to(ctx, pointer_temp, 1);
            nominal_id = base_type.pointee_nominal;
        } else {
            base_address = lower_address_of(ctx, expr->as.field.base);
            if (base_address < 0)
                return -1;
            if (base_type.kind == NOLL_TYPE_REF_NOMINAL)
                nominal_id = base_type.nominal_id;
            else if (base_type.kind == NOLL_TYPE_REF_POINTER)
                nominal_id = base_type.pointee_nominal;
        }
        if (base_address < 0 || nominal_id < 0){
            ctx->status = IR_LOWER_INVALID_AST;
            return -1;
        }
        const NollField *field = noll_types_field(nominal_id, expr->as.field.field, strlen(expr->as.field.field));
        if (!field){
            ctx->status = IR_LOWER_INVALID_AST;
            return -1;
        }
        if (!field->offset)
            return base_address;
        int offset = emit_int_const(ctx, (int64_t)field->offset);
        if (offset < 0)
            return -1;
        return emit_int_binary(ctx, BINARY_ADD, base_address, offset);
    }
    case EXPR_INDEX: {
        int kind = 0;
        return lower_index_address(ctx, expr->as.index.base, expr->as.index.index, &kind);
    }
    case EXPR_UNARY:
        if (expr->as.unary.op == UNARY_DEREF){
            int pointer_temp = -1;
            lower_expr(ctx, expr->as.unary.operand, &pointer_temp);
            if (ctx->status != IR_LOWER_OK || pointer_temp < 0)
                return -1;
            return emit_cast_to(ctx, pointer_temp, 1);
        }
        break;
    default:
        break;
    }
    ctx->status = IR_LOWER_INVALID_AST;
    return -1;
}
static void emit_store_mem(Lowerer *ctx, int address, int value_temp, int kind){
    IrInstruction *instruction = make_instruction(IR_STORE_MEM);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    instruction->source1 = value_temp;
    instruction->source2 = address;
    set_instr_kind(instruction, kind);
    emit(ctx, instruction);
}
static int lower_array_elements(Lowerer *ctx, const Expr *init, int base_address, int elem_kind){
    /* init is EXPR_ARRAY_INIT or a symbol naming another array.
     * Caller has checked counts match. Returns last stored temp. */
    int last = -1;
    if (init->kind == EXPR_ARRAY_INIT){
        for (size_t i = 0; i < init->as.array_init.element_count; i++){
            int element = -1;
            lower_expr(ctx, init->as.array_init.elements[i], &element);
            if (ctx->status != IR_LOWER_OK || element < 0)
                return -1;
            element = emit_cast_to(ctx, element, elem_kind);
            if (ctx->status != IR_LOWER_OK)
                return -1;
            int offset = emit_int_const(ctx, (int64_t)(i * 8));
            if (offset < 0)
                return -1;
            int address = emit_int_binary(ctx, BINARY_ADD, base_address, offset);
            if (address < 0)
                return -1;
            emit_store_mem(ctx, address, element, elem_kind);
            if (ctx->status != IR_LOWER_OK)
                return -1;
            last = element;
        }
        return last;
    }
    /* Copy from another array variable. */
    int var_kind = 0;
    int source_id = scope_resolve_kind(ctx, init->as.symbol.name, &var_kind);
    if (source_id < 0)
        return -1;
    const VarBinding *source_binding = scope_find_binding(ctx, init->as.symbol.name);
    size_t count = source_binding ? source_binding->array_length : 0;
    if (!count){
        ctx->status = IR_LOWER_INVALID_AST;
        return -1;
    }
    int source_base = new_temp(ctx);
    if (source_base < 0)
        return -1;
    temp_kind_set(ctx, source_base, 1);
    IrInstruction *addr_instr = make_instruction(IR_ADDR);
    if (!addr_instr){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    addr_instr->destination = source_base;
    addr_instr->variable_id = source_id;
    addr_instr->name = copy_string(init->as.symbol.name);
    if (!addr_instr->name){
        instruction_free(addr_instr);
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    set_instr_kind(addr_instr, 1);
    emit(ctx, addr_instr);
    for (size_t i = 0; i < count; i++){
        int offset = emit_int_const(ctx, (int64_t)(i * 8));
        if (offset < 0)
            return -1;
        int load_address = emit_int_binary(ctx, BINARY_ADD, source_base, offset);
        if (load_address < 0)
            return -1;
        int loaded = new_temp(ctx);
        if (loaded < 0)
            return -1;
        temp_kind_set(ctx, loaded, (elem_kind == 3 || elem_kind == 4) ? 1 : elem_kind);
        IrInstruction *load = make_instruction(IR_LOAD_MEM);
        if (!load){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return -1;
        }
        load->destination = loaded;
        load->source1 = load_address;
        set_instr_kind(load, elem_kind);
        emit(ctx, load);
        int store_address = emit_int_binary(ctx, BINARY_ADD, base_address, offset);
        if (store_address < 0)
            return -1;
        emit_store_mem(ctx, store_address, loaded, elem_kind);
        if (ctx->status != IR_LOWER_OK)
            return -1;
        last = loaded;
    }
    return last;
}
static int emit_wrap_to(Lowerer *ctx, int temp, NollType target){
    if (ctx->status != IR_LOWER_OK || temp < 0)
        return temp;
    int width = 0;
    int is_unsigned = 0;
    switch (target){
    case NOLL_TYPE_I8: width = 8; break;
    case NOLL_TYPE_U8: width = 8; is_unsigned = 1; break;
    case NOLL_TYPE_I16: width = 16; break;
    case NOLL_TYPE_U16: width = 16; is_unsigned = 1; break;
    case NOLL_TYPE_I32: width = 32; break;
    case NOLL_TYPE_U32: width = 32; is_unsigned = 1; break;
    case NOLL_TYPE_BOOL: {
        /* Normalize to a clean 0/1: a float-typed temp is already a
         * legacy numeric result and must not be reinterpreted,
         * while an integer/bool temp (e.g. a _Bool returned in AL
         * by C, upper bits unspecified) is truncated to its low
         * byte and cast back to bool. */
        if (temp_kind_of(ctx, temp) == 0)
            return temp;
        int converted = emit_cast_to(ctx, temp, 1);
        if (ctx->status != IR_LOWER_OK || converted < 0)
            return converted;
        int destination = new_temp(ctx);
        if (destination < 0)
            return -1;
        temp_kind_set(ctx, destination, 1);
        IrInstruction *instruction = make_instruction(IR_TRUNC);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return -1;
        }
        instruction->destination = destination;
        instruction->source1 = converted;
        instruction->int_value = 8 | (1 << 8);
        set_instr_kind(instruction, 1);
        emit(ctx, instruction);
        if (ctx->status != IR_LOWER_OK)
            return -1;
        return emit_cast_to(ctx, destination, 2);
    }
    default:
        return temp;
    }
    int converted = emit_cast_to(ctx, temp, 1);
    if (ctx->status != IR_LOWER_OK || converted < 0)
        return converted;
    int destination = new_temp(ctx);
    if (destination < 0)
        return -1;
    temp_kind_set(ctx, destination, 1);
    IrInstruction *instruction = make_instruction(IR_TRUNC);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    instruction->destination = destination;
    instruction->source1 = converted;
    instruction->int_value = width | (is_unsigned << 8);
    set_instr_kind(instruction, 1);
    emit(ctx, instruction);
    return destination;
}
static int expr_scalar_type(Lowerer *ctx, const Expr *expr, NollType *out){
    if (!expr)
        return 0;
    switch (expr->kind){
    case EXPR_NUMBER:
        *out = expr->as.number.lexeme && (strchr(expr->as.number.lexeme, '.') || strchr(expr->as.number.lexeme, 'e') || strchr(expr->as.number.lexeme, 'E')) ? NOLL_TYPE_F64 : NOLL_TYPE_I64;
        return 1;
    case EXPR_BOOL:
        *out = NOLL_TYPE_BOOL;
        return 1;
    case EXPR_SYMBOL: {
        const VarBinding *binding = scope_find_binding(ctx, expr->as.symbol.name);
        if (!binding || binding->array_length)
            return 0;
        *out = binding->scalar_type;
        return binding->scalar_type != NOLL_TYPE_INVALID;
    }
    case EXPR_UNARY:
        if (expr->as.unary.op == UNARY_DEREF){
            const VarBinding *binding = NULL;
            (void)binding;
            return expr_pointee_kind(ctx, expr->as.unary.operand, &(int){0}) && (*out = NOLL_TYPE_INVALID, 0);
        }
        if (expr->as.unary.op == UNARY_NEGATIVE || expr->as.unary.op == UNARY_POSITIVE)
            return expr_scalar_type(ctx, expr->as.unary.operand, out);
        *out = NOLL_TYPE_BOOL;
        return 1;
    case EXPR_BINARY: {
        if (expr->as.binary.op == BINARY_EQ || expr->as.binary.op == BINARY_NE ||
            expr->as.binary.op == BINARY_LT || expr->as.binary.op == BINARY_LE ||
            expr->as.binary.op == BINARY_GT || expr->as.binary.op == BINARY_GE ||
            expr->as.binary.op == BINARY_AND || expr->as.binary.op == BINARY_OR){
            *out = NOLL_TYPE_BOOL;
            return 1;
        }
        NollType left = NOLL_TYPE_INVALID;
        NollType right = NOLL_TYPE_INVALID;
        int have_left = expr_scalar_type(ctx, expr->as.binary.left, &left);
        int have_right = expr_scalar_type(ctx, expr->as.binary.right, &right);
        if (have_left && left != NOLL_TYPE_I64 && left != NOLL_TYPE_F64 && left != NOLL_TYPE_BOOL){
            *out = left;
            return 1;
        }
        if (have_right && right != NOLL_TYPE_I64 && right != NOLL_TYPE_F64 && right != NOLL_TYPE_BOOL){
            *out = right;
            return 1;
        }
        if (have_left){
            *out = left;
            return 1;
        }
        if (have_right){
            *out = right;
            return 1;
        }
        return 0;
    }
    case EXPR_CALL: {
        if (strcmp(expr->as.call.name, "to_i8") == 0){ *out = NOLL_TYPE_I8; return 1; }
        if (strcmp(expr->as.call.name, "to_i16") == 0){ *out = NOLL_TYPE_I16; return 1; }
        if (strcmp(expr->as.call.name, "to_i32") == 0){ *out = NOLL_TYPE_I32; return 1; }
        if (strcmp(expr->as.call.name, "to_u8") == 0){ *out = NOLL_TYPE_U8; return 1; }
        if (strcmp(expr->as.call.name, "to_u16") == 0){ *out = NOLL_TYPE_U16; return 1; }
        if (strcmp(expr->as.call.name, "to_u32") == 0){ *out = NOLL_TYPE_U32; return 1; }
        if (strcmp(expr->as.call.name, "to_u64") == 0){ *out = NOLL_TYPE_U64; return 1; }
        if (strcmp(expr->as.call.name, "to_i64") == 0){ *out = NOLL_TYPE_I64; return 1; }
        if (strcmp(expr->as.call.name, "to_f64") == 0){ *out = NOLL_TYPE_F64; return 1; }
        const FuncBinding *binding = fscope_lookup(ctx, expr->as.call.name);
        if (binding && binding->decl && binding->decl->as.function.return_type.kind == NOLL_TYPE_REF_SCALAR){
            *out = binding->decl->as.function.return_type.scalar;
            return 1;
        }
        return 0;
    }
    case EXPR_INDEX:
        return expr_element_kind(ctx, expr->as.index.base, &(int){0}) && (*out = NOLL_TYPE_INVALID, 0);
    default:
        return 0;
    }
}
static void emit_binding(Lowerer *ctx, IrOp op, const char *name, int variable_id, int source, size_t array_length){
    if (!name || !name[0]){
        ctx->status = IR_LOWER_INVALID_AST;
        return;
    }
    IrInstruction *instruction = make_instruction(op);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    instruction->source1 = source;
    instruction->variable_id = variable_id;
    set_instr_kind(instruction, temp_kind_of(ctx, source));
    instruction->array_length = array_length;
    instruction->name = copy_string(name);
    if (!instruction->name){
        instruction_free(instruction);
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    emit(ctx, instruction);
}
static void lower_stmt(Lowerer *ctx, const Stmt *stmt){
    if (ctx->status != IR_LOWER_OK)
        return;
    if (!stmt){
        ctx->status = IR_LOWER_INVALID_AST;
        return;
    }
    ctx->cur_stmt = stmt;
    ctx->cur_line = stmt->line;
    ctx->cur_column = stmt->column;
    switch (stmt->kind){
    case STMT_EXPRESSION: {
        int value = -1;
        lower_expr(ctx, stmt->as.expression, &value);
        if (ctx->status == IR_LOWER_OK){
            emit_mov(ctx, ctx->result_temp, value);
        }
        return;
    }
    case STMT_LET: {
        if (!stmt->as.let.name || !stmt->as.let.name[0]){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        {
            NollTypeRef effective_let_ref = stmt->as.let.type;
            if (noll_type_ref_is_invalid(effective_let_ref)){
                NollTypeRef inferred = noll_type_ref_scalar(NOLL_TYPE_INVALID);
                if (stmt->as.let.initializer && expr_type_ref_of(ctx, stmt->as.let.initializer, &inferred))
                    effective_let_ref = inferred;
            }
            if (nominal_is_object_ref(effective_let_ref)){
            NollTypeRef declared = effective_let_ref;
            const NollNominal *entry = noll_types_nominal(declared.nominal_id);
            if (!noll_types_layout(declared.nominal_id)){
                ctx->status = IR_LOWER_INVALID_AST;
                return;
            }
            size_t units = (entry->size + 7) / 8;
            if (!units)
                units = 1;
            int variable_id = -1;
            int created = 0;
            declare_variable_ref(ctx, stmt->as.let.name, declared, &variable_id, &created);
            if (ctx->status != IR_LOWER_OK)
                return;
            if (created){
                int zero = emit_int_const(ctx, 0);
                if (zero < 0)
                    return;
                emit_binding(ctx, IR_DECLARE, stmt->as.let.name, variable_id, zero, units);
                if (ctx->status != IR_LOWER_OK)
                    return;
            }
            int address = lower_address_of(ctx, &(Expr){ .kind = EXPR_SYMBOL, .as.symbol.name = stmt->as.let.name });
            if (address < 0)
                return;
            if (lower_struct_init_into(ctx, address, declared.nominal_id, stmt->as.let.initializer) < 0)
                return;
            return;
            }
        }
        if (stmt->as.let.type.kind == NOLL_TYPE_REF_ARRAY){
            NollTypeRef declared = stmt->as.let.type;
            int elem_kind = type_kind_of(noll_type_ref_scalar(declared.scalar));
            int variable_id = -1;
            int created = 0;
            declare_variable_ref(ctx, stmt->as.let.name, declared, &variable_id, &created);
            if (ctx->status != IR_LOWER_OK)
                return;
            int zero = emit_int_const(ctx, 0);
            if (zero < 0)
                return;
            zero = emit_cast_to(ctx, zero, elem_kind);
            if (ctx->status != IR_LOWER_OK)
                return;
            if (created)
                emit_binding(ctx, IR_DECLARE, stmt->as.let.name, variable_id, zero, declared.array_length);
            int base_address = new_temp(ctx);
            if (base_address < 0)
                return;
            temp_kind_set(ctx, base_address, 1);
            IrInstruction *addr_instr = make_instruction(IR_ADDR);
            if (!addr_instr){
                ctx->status = IR_LOWER_OUT_OF_MEMORY;
                return;
            }
            addr_instr->destination = base_address;
            addr_instr->variable_id = variable_id;
            addr_instr->name = copy_string(stmt->as.let.name);
            if (!addr_instr->name){
                instruction_free(addr_instr);
                ctx->status = IR_LOWER_OUT_OF_MEMORY;
                return;
            }
            set_instr_kind(addr_instr, 1);
            emit(ctx, addr_instr);
            int last = lower_array_elements(ctx, stmt->as.let.initializer, base_address, elem_kind);
            if (ctx->status == IR_LOWER_OK && last >= 0)
                emit_mov(ctx, ctx->result_temp, last);
            return;
        }
        int value = -1;
        lower_expr(ctx, stmt->as.let.initializer, &value);
        if (ctx->status != IR_LOWER_OK)
            return;
        NollTypeRef let_ref = stmt->as.let.type;
        if (noll_type_ref_is_invalid(let_ref)){
            NollTypeRef inferred = noll_type_ref_scalar(NOLL_TYPE_INVALID);
            if (expr_type_ref_of(ctx, stmt->as.let.initializer, &inferred) && inferred.kind != NOLL_TYPE_REF_SCALAR && inferred.kind != NOLL_TYPE_REF_NULL)
                let_ref = inferred;
        }
        int variable_id = -1;
        int created = 0;
        declare_variable_ref(ctx, stmt->as.let.name, let_ref, &variable_id, &created);
        if (ctx->status == IR_LOWER_OK){
            int binding_is_int = 0;
            scope_resolve_kind(ctx, stmt->as.let.name, &binding_is_int);
            value = emit_cast_to(ctx, value, binding_is_int);
            const VarBinding *binding = scope_find_binding(ctx, stmt->as.let.name);
            if (binding && binding->scalar_type != NOLL_TYPE_INVALID)
                value = emit_wrap_to(ctx, value, binding->scalar_type);
        }
        if (ctx->status == IR_LOWER_OK)
            emit_binding(ctx, created ? IR_DECLARE : IR_STORE, stmt->as.let.name, variable_id, value, 0);
        return;
    }
    case STMT_AGGREGATE:
        return;
    case STMT_ASSIGN_FIELD: {
        Expr field_view;
        memset(&field_view, 0, sizeof(field_view));
        field_view.kind = EXPR_FIELD;
        field_view.as.field.base = stmt->as.assign_field.base;
        field_view.as.field.field = stmt->as.assign_field.field;
        NollTypeRef field_type;
        if (!expr_type_ref_of(ctx, &field_view, &field_type)){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        int address = lower_address_of(ctx, &field_view);
        if (address < 0)
            return;
        if (nominal_is_object_ref(field_type)){
            if (lower_struct_init_into(ctx, address, field_type.nominal_id, stmt->as.assign_field.value) < 0)
                return;
            return;
        }
        if (field_type.kind == NOLL_TYPE_REF_ARRAY){
            if (stmt->as.assign_field.value->kind == EXPR_ARRAY_INIT){
                int elem_kind = ref_category_kind_ir(field_type.elem_nominal >= 0
                    ? noll_type_ref_nominal(field_type.elem_nominal)
                    : noll_type_ref_scalar(field_type.scalar));
                for (size_t e = 0; e < stmt->as.assign_field.value->as.array_init.element_count; e++){
                    int element = -1;
                    lower_expr(ctx, stmt->as.assign_field.value->as.array_init.elements[e], &element);
                    if (ctx->status != IR_LOWER_OK || element < 0)
                        return;
                    element = emit_cast_to(ctx, element, elem_kind);
                    if (field_type.elem_nominal < 0)
                        element = emit_wrap_to(ctx, element, field_type.scalar);
                    if (ctx->status != IR_LOWER_OK)
                        return;
                    int elem_address = address;
                    if (e){
                        int offset = emit_int_const(ctx, (int64_t)(e * 8));
                        if (offset < 0)
                            return;
                        elem_address = emit_int_binary(ctx, BINARY_ADD, address, offset);
                        if (elem_address < 0)
                            return;
                    }
                    emit_store_mem(ctx, elem_address, element, elem_kind);
                    if (ctx->status != IR_LOWER_OK)
                        return;
                }
                return;
            }
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        int value = -1;
        lower_expr(ctx, stmt->as.assign_field.value, &value);
        if (ctx->status != IR_LOWER_OK || value < 0)
            return;
        value = emit_cast_to(ctx, value, ref_category_kind_ir(field_type));
        if (field_type.kind == NOLL_TYPE_REF_SCALAR)
            value = emit_wrap_to(ctx, value, field_type.scalar);
        else if (field_type.kind == NOLL_TYPE_REF_NOMINAL)
            value = emit_wrap_to(ctx, value, noll_types_nominal(field_type.nominal_id)->underlying);
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_store_mem(ctx, address, value, ref_category_kind_ir(field_type));
        if (ctx->status == IR_LOWER_OK)
            emit_mov(ctx, ctx->result_temp, value);
        return;
    }
    case STMT_ASSIGN_DEREF: {
        int kind = 0;
        if (!expr_pointee_kind(ctx, stmt->as.assign_deref.pointer, &kind)){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        int pointer_temp = -1;
        lower_expr(ctx, stmt->as.assign_deref.pointer, &pointer_temp);
        if (ctx->status != IR_LOWER_OK)
            return;
        pointer_temp = emit_cast_to(ctx, pointer_temp, 1);
        if (ctx->status != IR_LOWER_OK)
            return;
        int value = -1;
        lower_expr(ctx, stmt->as.assign_deref.value, &value);
        if (ctx->status != IR_LOWER_OK)
            return;
        value = emit_cast_to(ctx, value, kind);
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_store_mem(ctx, pointer_temp, value, kind);
        if (ctx->status == IR_LOWER_OK)
            emit_mov(ctx, ctx->result_temp, value);
        return;
    }
    case STMT_ASSIGN_INDEX: {
        int kind = 0;
        int address = lower_index_address(ctx, stmt->as.assign_index.base, stmt->as.assign_index.index, &kind);
        if (address < 0)
            return;
        int value = -1;
        lower_expr(ctx, stmt->as.assign_index.value, &value);
        if (ctx->status != IR_LOWER_OK)
            return;
        value = emit_cast_to(ctx, value, kind);
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_store_mem(ctx, address, value, kind);
        if (ctx->status == IR_LOWER_OK)
            emit_mov(ctx, ctx->result_temp, value);
        return;
    }
    case STMT_ASSIGN: {
        if (!stmt->as.assign.name || !stmt->as.assign.name[0]){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        {
            const VarBinding *target = scope_find_binding(ctx, stmt->as.assign.name);
            if (target && nominal_is_object_ref(target->ref)){
                int var_kind = 0;
                int variable_id = scope_resolve_kind(ctx, stmt->as.assign.name, &var_kind);
                if (variable_id < 0)
                    return;
                int address = lower_address_of(ctx, &(Expr){ .kind = EXPR_SYMBOL, .as.symbol.name = stmt->as.assign.name });
                if (address < 0)
                    return;
                if (lower_struct_init_into(ctx, address, target->ref.nominal_id, stmt->as.assign.value) < 0)
                    return;
                return;
            }
            if (target && target->array_length){
                int var_kind = 0;
                int variable_id = scope_resolve_kind(ctx, stmt->as.assign.name, &var_kind);
                if (variable_id < 0)
                    return;
                int base_address = new_temp(ctx);
                if (base_address < 0)
                    return;
                temp_kind_set(ctx, base_address, 1);
                IrInstruction *addr_instr = make_instruction(IR_ADDR);
                if (!addr_instr){
                    ctx->status = IR_LOWER_OUT_OF_MEMORY;
                    return;
                }
                addr_instr->destination = base_address;
                addr_instr->variable_id = variable_id;
                addr_instr->name = copy_string(stmt->as.assign.name);
                if (!addr_instr->name){
                    instruction_free(addr_instr);
                    ctx->status = IR_LOWER_OUT_OF_MEMORY;
                    return;
                }
                set_instr_kind(addr_instr, 1);
                emit(ctx, addr_instr);
                int last = lower_array_elements(ctx, stmt->as.assign.value, base_address, target->elem_kind);
                if (ctx->status == IR_LOWER_OK && last >= 0)
                    emit_mov(ctx, ctx->result_temp, last);
                return;
            }
        }
        int value = -1;
        lower_expr(ctx, stmt->as.assign.value, &value);
        if (ctx->status != IR_LOWER_OK)
            return;
        int assign_is_int = 0;
        int variable_id = scope_resolve_kind(ctx, stmt->as.assign.name, &assign_is_int);
        if (variable_id < 0){
            if (ctx->status == IR_LOWER_OK)
                ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        value = emit_cast_to(ctx, value, assign_is_int);
        if (ctx->status != IR_LOWER_OK)
            return;
        {
            const VarBinding *binding = scope_find_binding(ctx, stmt->as.assign.name);
            if (binding && binding->scalar_type != NOLL_TYPE_INVALID)
                value = emit_wrap_to(ctx, value, binding->scalar_type);
            if (ctx->status != IR_LOWER_OK)
                return;
        }
        emit_binding(ctx, IR_STORE, stmt->as.assign.name, variable_id, value, 0);
        if (ctx->status == IR_LOWER_OK)
            emit_mov(ctx, ctx->result_temp, value);
        return;
    }
    case STMT_BLOCK: {
        if (stmt->as.block.statement_count && !stmt->as.block.statements){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        DeclEntry *saved_entries = ctx->predeclared;
        size_t saved_count = ctx->predeclared_count;
        size_t saved_capacity = ctx->predeclared_capacity;
        DeclEntry *map = NULL;
        size_t map_count = 0;
        size_t map_capacity = 0;
        ctx->predeclared = NULL;
        ctx->predeclared_count = 0;
        ctx->predeclared_capacity = 0;
        int var_entered = 0;
        int func_entered = 0;
        size_t defer_mark = ctx->defer_count;
        ctx->block_depth++;
        scope_enter(ctx);
        if (ctx->status == IR_LOWER_OK){
            var_entered = 1;
            fscope_enter(ctx);
            func_entered = ctx->status == IR_LOWER_OK;
        }
        if (ctx->status == IR_LOWER_OK)
            emit_const_kind(ctx, ctx->result_temp, temp_kind_of(ctx, ctx->result_temp));
        for (size_t i = 0; ctx->status == IR_LOWER_OK && i < stmt->as.block.statement_count; i++){
            const Stmt *child = stmt->as.block.statements[i];
            if (child && child->kind == STMT_EXTERN){
                if (!child->as.function.name || !child->as.function.name[0]){
                    ctx->status = IR_LOWER_INVALID_AST;
                    break;
                }
                fscope_declare_decl(ctx, child->as.function.name, -2, child);
                continue;
            }
            if (!child || child->kind != STMT_FUNCTION)
                continue;
            if (!child->as.function.name || !child->as.function.name[0]){
                ctx->status = IR_LOWER_INVALID_AST;
                break;
            }
            int function_id = alloc_function_id(ctx);
            if (function_id < 0)
                break;
            size_t function_index = 0;
            IrLowerStatus status = add_function_with_id(ctx->module, child->as.function.name,
                child->as.function.parameters, child->as.function.parameter_count, NULL, function_id, ctx->function_id, &function_index);
            if (status != IR_LOWER_OK){
                ctx->status = status;
                break;
            }
            if (map_count == map_capacity){
                size_t next_capacity = map_capacity ? map_capacity * 2 : 8;
                if (next_capacity < map_capacity || next_capacity > SIZE_MAX / sizeof(*map)){
                    ctx->status = IR_LOWER_OUT_OF_MEMORY;
                    break;
                }
                DeclEntry *next = realloc(map, next_capacity * sizeof(*next));
                if (!next){
                    ctx->status = IR_LOWER_OUT_OF_MEMORY;
                    break;
                }
                map = next;
                map_capacity = next_capacity;
            }
            map[map_count].stmt = child;
            map[map_count].function_index = function_index;
            map_count++;
            ctx->predeclared = map;
            ctx->predeclared_count = map_count;
            ctx->predeclared_capacity = map_capacity;
            fscope_declare_decl(ctx, child->as.function.name, function_id, child);
        }
        for (size_t i = 0; ctx->status == IR_LOWER_OK && i < stmt->as.block.statement_count; i++)
            lower_stmt(ctx, stmt->as.block.statements[i]);
        defer_emit_down_to(ctx, defer_mark);
        ctx->defer_count = defer_mark;
        ctx->block_depth--;
        if (func_entered)
            fscope_exit(ctx);
        if (var_entered)
            scope_exit(ctx);
        ctx->predeclared = saved_entries;
        ctx->predeclared_count = saved_count;
        ctx->predeclared_capacity = saved_capacity;
        free(map);
        return;
    }
    case STMT_RETURN: {
        int value = -1;
        if (stmt->as.return_statement.value){
            lower_expr(ctx, stmt->as.return_statement.value, &value);
            if (ctx->status != IR_LOWER_OK)
                return;
        } else {
            value = new_temp(ctx);
            if (value < 0)
                return;
            temp_kind_set(ctx, value, ctx->return_kind);
            IrInstruction *constant = make_instruction(IR_CONST);
            if (!constant){
                ctx->status = IR_LOWER_OUT_OF_MEMORY;
                return;
            }
            constant->destination = value;
            set_instr_kind(constant, ctx->return_kind);
            emit(ctx, constant);
            if (ctx->status != IR_LOWER_OK)
                return;
        }
        if (ctx->return_is_aggregate){
            value = emit_cast_to(ctx, value, 1);
            if (ctx->status != IR_LOWER_OK)
                return;
            if (emit_aggregate_return_copy(ctx, value) < 0)
                return;
            defer_emit_down_to(ctx, 0);
            if (ctx->status != IR_LOWER_OK)
                return;
            int zero = emit_int_const(ctx, 0);
            if (zero < 0)
                return;
            IrInstruction *instruction = make_instruction(IR_RETURN);
            if (!instruction){
                ctx->status = IR_LOWER_OUT_OF_MEMORY;
                return;
            }
            instruction->source1 = zero;
            set_instr_kind(instruction, 1);
            emit(ctx, instruction);
            return;
        }
        value = emit_cast_to(ctx, value, ctx->return_kind);
        if (ctx->status != IR_LOWER_OK)
            return;
        value = emit_wrap_to(ctx, value, ctx->return_scalar);
        if (ctx->status != IR_LOWER_OK)
            return;
        defer_emit_down_to(ctx, 0);
        if (ctx->status != IR_LOWER_OK)
            return;
        IrInstruction *instruction = make_instruction(IR_RETURN);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->source1 = value;
        set_instr_kind(instruction, ctx->return_kind);
        emit(ctx, instruction);
        return;
    }
    case STMT_IF: {
        if (!stmt->as.if_statement.then_branch){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        int condition = -1;
        lower_expr(ctx, stmt->as.if_statement.condition, &condition);
        if (ctx->status != IR_LOWER_OK)
            return;
        int label_then = new_label(ctx);
        int label_else = new_label(ctx);
        int label_end = new_label(ctx);
        if (label_then < 0 || label_else < 0 || label_end < 0)
            return;
        emit_branch(ctx, condition, label_then);
        emit_jump(ctx, label_else);
        emit_label(ctx, label_then);
        lower_stmt(ctx, stmt->as.if_statement.then_branch);
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_jump(ctx, label_end);
        emit_label(ctx, label_else);
        if (stmt->as.if_statement.else_branch)
            lower_stmt(ctx, stmt->as.if_statement.else_branch);
        else
            emit_const_kind(ctx, ctx->result_temp, temp_kind_of(ctx, ctx->result_temp));
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_label(ctx, label_end);
        return;
    }
    case STMT_WHILE: {
        if (!stmt->as.while_statement.body){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        int label_condition = new_label(ctx);
        int label_body = new_label(ctx);
        int label_exit = new_label(ctx);
        if (label_condition < 0 || label_body < 0 || label_exit < 0)
            return;
        emit_const_kind(ctx, ctx->result_temp, temp_kind_of(ctx, ctx->result_temp));
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_label(ctx, label_condition);
        int condition = -1;
        lower_expr(ctx, stmt->as.while_statement.condition, &condition);
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_branch(ctx, condition, label_body);
        emit_jump(ctx, label_exit);
        emit_label(ctx, label_body);
        if (ctx->loop_depth >= 128){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        ctx->loop_break_labels[ctx->loop_depth] = label_exit;
        ctx->loop_continue_labels[ctx->loop_depth] = label_condition;
        ctx->loop_defer_base[ctx->loop_depth] = (int)ctx->defer_count;
        ctx->loop_depth++;
        lower_stmt(ctx, stmt->as.while_statement.body);
        ctx->loop_depth--;
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_jump(ctx, label_condition);
        emit_label(ctx, label_exit);
        return;
    }
    case STMT_FOR: {
        int label_condition = new_label(ctx);
        int label_body = new_label(ctx);
        int label_step = new_label(ctx);
        int label_exit = new_label(ctx);
        if (label_condition < 0 || label_body < 0 || label_step < 0 || label_exit < 0)
            return;
        if (ctx->loop_depth >= 128){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        scope_enter(ctx);
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_const_kind(ctx, ctx->result_temp, temp_kind_of(ctx, ctx->result_temp));
        if (ctx->status != IR_LOWER_OK)
            return;
        if (stmt->as.for_statement.init)
            lower_stmt(ctx, stmt->as.for_statement.init);
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_label(ctx, label_condition);
        if (stmt->as.for_statement.condition){
            int condition = -1;
            lower_expr(ctx, stmt->as.for_statement.condition, &condition);
            if (ctx->status != IR_LOWER_OK)
                return;
            emit_branch(ctx, condition, label_body);
            emit_jump(ctx, label_exit);
        }
        emit_label(ctx, label_body);
        ctx->loop_break_labels[ctx->loop_depth] = label_exit;
        ctx->loop_continue_labels[ctx->loop_depth] = label_step;
        ctx->loop_defer_base[ctx->loop_depth] = (int)ctx->defer_count;
        ctx->loop_depth++;
        lower_stmt(ctx, stmt->as.for_statement.body);
        ctx->loop_depth--;
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_label(ctx, label_step);
        if (stmt->as.for_statement.step)
            lower_stmt(ctx, stmt->as.for_statement.step);
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_jump(ctx, label_condition);
        emit_label(ctx, label_exit);
        scope_exit(ctx);
        return;
    }
    case STMT_BREAK:
        if (ctx->loop_depth <= 0){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        defer_emit_down_to(ctx, (size_t)ctx->loop_defer_base[ctx->loop_depth - 1]);
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_jump(ctx, ctx->loop_break_labels[ctx->loop_depth - 1]);
        return;
    case STMT_CONTINUE:
        if (ctx->loop_depth <= 0){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        defer_emit_down_to(ctx, (size_t)ctx->loop_defer_base[ctx->loop_depth - 1]);
        if (ctx->status != IR_LOWER_OK)
            return;
        emit_jump(ctx, ctx->loop_continue_labels[ctx->loop_depth - 1]);
        return;
    case STMT_DEFER:
        defer_push(ctx, stmt->as.defer_stmt.stmt);
        return;
    case STMT_EXTERN: {
        if (!stmt->as.function.name || !stmt->as.function.name[0]){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        fscope_declare_decl(ctx, stmt->as.function.name, -2, stmt);
        return;
    }
    case STMT_FUNCTION: {
        if (!stmt->as.function.body || !stmt->as.function.name || !stmt->as.function.name[0]){
            ctx->status = IR_LOWER_INVALID_AST;
            return;
        }
        size_t index = 0;
        int function_id = -1;
        int found = 0;
        for (size_t i = 0; i < ctx->predeclared_count; i++){
            if (ctx->predeclared[i].stmt == stmt){
                index = ctx->predeclared[i].function_index;
                function_id = ctx->module->functions[index].id;
                found = 1;
                break;
            }
        }
        if (!found){
            function_id = alloc_function_id(ctx);
            if (function_id < 0)
                return;
            IrLowerStatus status = add_function_with_id(ctx->module, stmt->as.function.name,
                stmt->as.function.parameters, stmt->as.function.parameter_count, NULL, function_id, ctx->function_id, &index);
            if (status != IR_LOWER_OK){
                ctx->status = status;
                return;
            }
            fscope_declare_decl(ctx, stmt->as.function.name, function_id, stmt);
            if (ctx->status != IR_LOWER_OK)
                return;
        }
        Lowerer child;
        memset(&child, 0, sizeof(child));
        child.module = ctx->module;
        child.shared = ctx->shared;
        child.fscope = ctx->fscope;
        child.scope = ctx->scope;
        child.function_index = index;
        child.function_id = function_id;
        child.result_temp = -1;
        child.return_kind = type_kind_of(stmt->as.function.return_type);
        child.return_scalar = stmt->as.function.return_type.kind == NOLL_TYPE_REF_SCALAR
            ? stmt->as.function.return_type.scalar : NOLL_TYPE_INVALID;
        child.return_ref = stmt->as.function.return_type;
        child.return_is_aggregate = ref_is_aggregate(stmt->as.function.return_type);
        if (child.return_is_aggregate)
            child.return_kind = 1;
        child.hidden_result_id = -1;
        child.typed = ctx->typed || !noll_type_ref_is_invalid(stmt->as.function.return_type);
        if (!child.typed && stmt->as.function.parameter_types){
            for (size_t pi = 0; pi < stmt->as.function.parameter_count; pi++){
                if (!noll_type_ref_is_invalid(stmt->as.function.parameter_types[pi]))
                    child.typed = 1;
            }
        }
        scope_enter(&child);
        int func_scope_entered = 0;
        if (child.status == IR_LOWER_OK){
            fscope_enter(&child);
            func_scope_entered = child.status == IR_LOWER_OK;
        }
        size_t parameter_count = stmt->as.function.parameter_count;
        size_t hidden_count = child.return_is_aggregate ? 1 : 0;
        if (child.return_is_aggregate && child.status == IR_LOWER_OK){
            int created = 0;
            declare_variable_kind(&child, "%sret", 1, &child.hidden_result_id, &created);
            if (child.status == IR_LOWER_OK && !created)
                child.status = IR_LOWER_INVALID_AST;
        }
        int *parameter_ids = NULL;
        if (child.status == IR_LOWER_OK && (parameter_count || hidden_count)){
            parameter_ids = calloc(parameter_count + hidden_count, sizeof(*parameter_ids));
            if (!parameter_ids)
                child.status = IR_LOWER_OUT_OF_MEMORY;
            else if (hidden_count)
                parameter_ids[0] = child.hidden_result_id;
        }
        for (size_t i = 0; child.status == IR_LOWER_OK && i < parameter_count; i++){
            const char *parameter = stmt->as.function.parameters[i];
            if (!parameter || !parameter[0]){
                child.status = IR_LOWER_INVALID_AST;
                break;
            }
            int created = 0;
            if (stmt->as.function.parameter_types)
                declare_variable_ref(&child, parameter, stmt->as.function.parameter_types[i], &parameter_ids[i + hidden_count], &created);
            else
                declare_variable_kind(&child, parameter, 0, &parameter_ids[i + hidden_count], &created);
            if (child.status == IR_LOWER_OK && !created)
                child.status = IR_LOWER_INVALID_AST;
        }
        if (child.status == IR_LOWER_OK && (parameter_count || hidden_count)){
            IrFunction *ir_function = &ctx->module->functions[index];
            if (hidden_count){
                char *hidden_name = copy_string("%sret");
                char **names = realloc(ir_function->parameters, (ir_function->parameter_count + 1) * sizeof(*names));
                if (!hidden_name || !names){
                    free(hidden_name);
                    free(names ? names : ir_function->parameters);
                    ir_function->parameters = names;
                    child.status = IR_LOWER_OUT_OF_MEMORY;
                } else {
                    memmove(names + 1, names, ir_function->parameter_count * sizeof(*names));
                    names[0] = hidden_name;
                    ir_function->parameters = names;
                    ir_function->parameter_count++;
                }
            }
            if (child.status == IR_LOWER_OK){
                size_t total_params = parameter_count + hidden_count;
                size_t *sizes = calloc(total_params, sizeof(*sizes));
                int *pkinds = calloc(total_params, sizeof(*pkinds));
                if (!sizes || !pkinds){
                    free(sizes);
                    free(pkinds);
                    child.status = IR_LOWER_OUT_OF_MEMORY;
                } else {
                    if (hidden_count)
                        pkinds[0] = 1;
                    for (size_t pi = 0; pi < parameter_count; pi++){
                        if (stmt->as.function.parameter_types && ref_is_aggregate(stmt->as.function.parameter_types[pi]))
                            sizes[pi + hidden_count] = ref_byte_size(stmt->as.function.parameter_types[pi]);
                        pkinds[pi + hidden_count] = stmt->as.function.parameter_types
                            ? type_kind_of(stmt->as.function.parameter_types[pi]) : 0;
                    }
                    ir_function->parameter_sizes = sizes;
                    ir_function->parameter_kinds = pkinds;
                    ir_function->return_size = child.return_is_aggregate ? ref_byte_size(stmt->as.function.return_type) : 0;
                    ir_function->return_is_aggregate = child.return_is_aggregate;
                    ir_function->parameter_ids = parameter_ids;
                    parameter_ids = NULL;
                }
            }
        }
        free(parameter_ids);
        if (child.status == IR_LOWER_OK){
            init_result_temp(&child);
        if (child.status == IR_LOWER_OK){
            /* Entry copies for aggregate parameters: the caller passed
             * the address of its copy in the parameter slot; copy the
             * bytes into this activation's own slot. */
            for (size_t pi = 0; pi < parameter_count && child.status == IR_LOWER_OK; pi++){
                if (!stmt->as.function.parameter_types || !ref_is_aggregate(stmt->as.function.parameter_types[pi]))
                    continue;
                int param_id = ctx->module->functions[index].parameter_ids[pi + hidden_count];
                int source_loaded = new_temp(&child);
                if (source_loaded < 0)
                    break;
                temp_kind_set(&child, source_loaded, 1);
                IrInstruction *load = make_instruction(IR_LOAD);
                if (!load){
                    child.status = IR_LOWER_OUT_OF_MEMORY;
                    break;
                }
                load->destination = source_loaded;
                load->variable_id = param_id;
                load->name = copy_string(stmt->as.function.parameters[pi]);
                if (!load->name){
                    instruction_free(load);
                    child.status = IR_LOWER_OUT_OF_MEMORY;
                    break;
                }
                set_instr_kind(load, 1);
                emit(&child, load);
                Expr symbol_view;
                memset(&symbol_view, 0, sizeof(symbol_view));
                symbol_view.kind = EXPR_SYMBOL;
                symbol_view.as.symbol.name = stmt->as.function.parameters[pi];
                int dst_address = lower_address_of(&child, &symbol_view);
                if (dst_address < 0)
                    break;
                if (lower_copy_aggregate(&child, dst_address, source_loaded, stmt->as.function.parameter_types[pi]) < 0)
                    break;
            }
        }

            {
                Stmt *synthetic_body = NULL;
                const Stmt *effective_body = stmt->as.function.body;
                if (match_down_recurrence(stmt, &synthetic_body))
                    effective_body = synthetic_body;
                lower_stmt(&child, effective_body);
                if (synthetic_body)
                    stmt_free(synthetic_body);
            }
            finish_function(&child);
        }
        if (child.status == IR_LOWER_OK){
            ctx->module->functions[index].captures = child.captures;
            ctx->module->functions[index].capture_count = child.capture_count;
            child.captures = NULL;
            child.capture_count = 0;
        }
        free(child.captures);
        free(child.temp_kinds);
        free(child.defers);
        if (child.scope)
            scope_exit(&child);
        if (func_scope_entered)
            fscope_exit(&child);
        if (child.status != IR_LOWER_OK)
            ctx->status = child.status;
        return;
    }
    default:
        ctx->status = IR_LOWER_UNSUPPORTED;
        return;
    }
}
static int emit_aggregate_return_copy(Lowerer *ctx, int value_address){
    if (!ctx->return_is_aggregate || ctx->hidden_result_id < 0)
        return 0;
    int hidden_loaded = new_temp(ctx);
    if (hidden_loaded < 0)
        return -1;
    temp_kind_set(ctx, hidden_loaded, 1);
    IrInstruction *load = make_instruction(IR_LOAD);
    if (!load){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    load->destination = hidden_loaded;
    load->variable_id = ctx->hidden_result_id;
    load->name = copy_string("%sret");
    if (!load->name){
        instruction_free(load);
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return -1;
    }
    set_instr_kind(load, 1);
    emit(ctx, load);
    if (ctx->status != IR_LOWER_OK)
        return -1;
    return lower_copy_aggregate(ctx, hidden_loaded, value_address, ctx->return_ref) >= 0 ? 0 : -1;
}
static void finish_function(Lowerer *ctx){
    if (ctx->status != IR_LOWER_OK)
        return;
    if (ctx->return_is_aggregate){
        if (emit_aggregate_return_copy(ctx, ctx->result_temp) < 0)
            return;
        int zero = emit_int_const(ctx, 0);
        if (zero < 0)
            return;
        IrInstruction *instruction = make_instruction(IR_RETURN);
        if (!instruction){
            ctx->status = IR_LOWER_OUT_OF_MEMORY;
            return;
        }
        instruction->source1 = zero;
        set_instr_kind(instruction, 1);
        emit(ctx, instruction);
        return;
    }
    int returned = ctx->result_temp;
    IrInstruction *instruction = make_instruction(IR_RETURN);
    if (!instruction){
        ctx->status = IR_LOWER_OUT_OF_MEMORY;
        return;
    }
    instruction->source1 = returned;
    set_instr_kind(instruction, temp_kind_of(ctx, returned));
    emit(ctx, instruction);
}
IrLowerStatus ir_lower_statement_diag(const Stmt *statement, IrModule **result, IrLowerDiagnostic *diagnostic){
    if (diagnostic)
        memset(diagnostic, 0, sizeof(*diagnostic));
    if (result)
        *result = NULL;
    if (!statement || !result){
        if (diagnostic)
            diagnostic->status = IR_LOWER_INVALID_AST;
        return IR_LOWER_INVALID_AST;
    }
    ast_reduce_canonical_loops((Stmt *)statement);
    IrModule *module = ir_module_new();
    if (!module){
        if (diagnostic)
            diagnostic->status = IR_LOWER_OUT_OF_MEMORY;
        return IR_LOWER_OUT_OF_MEMORY;
    }
    SharedState *shared = calloc(1, sizeof(*shared));
    if (!shared){
        ir_module_free(module);
        return IR_LOWER_OUT_OF_MEMORY;
    }
    size_t index = 0;
    int main_function_id = shared->next_function_id++;
    IrLowerStatus status = add_function_with_id(module, "main", NULL, 0, NULL, main_function_id, -1, &index);
    if (status != IR_LOWER_OK){
        free(shared);
        ir_module_free(module);
        if (diagnostic)
            diagnostic->status = status;
        return status;
    }
    Lowerer ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.module = module;
    ctx.shared = shared;
    ctx.function_index = index;
    ctx.function_id = main_function_id;
    ctx.result_temp = -1;
    scope_enter(&ctx);
    fscope_enter(&ctx);
    init_result_temp(&ctx);
    lower_stmt(&ctx, statement);
    finish_function(&ctx);
    scope_free_chain(ctx.scope);
    fscope_free_chain(ctx.fscope);
    free(ctx.temp_kinds);
    free(ctx.defers);
    for (size_t i = 0; i < shared->extern_count; i++)
        free(shared->extern_names[i]);
    free(shared->extern_names);
    free(shared);
    if (ctx.status != IR_LOWER_OK){
        if (diagnostic){
            diagnostic->status = ctx.status;
            diagnostic->statement = ctx.cur_stmt;
            diagnostic->expression = ctx.cur_expr;
            if (ctx.cur_expr && ctx.cur_expr->line){
                diagnostic->line = ctx.cur_expr->line;
                diagnostic->column = ctx.cur_expr->column;
            } else if (ctx.cur_stmt){
                diagnostic->line = ctx.cur_stmt->line;
                diagnostic->column = ctx.cur_stmt->column;
            }
        }
        ir_module_free(module);
        return ctx.status;
    }
    if (diagnostic)
        diagnostic->status = IR_LOWER_OK;
    *result = module;
    return IR_LOWER_OK;
}
IrLowerStatus ir_lower_statement(const Stmt *statement, IrModule **result){
    return ir_lower_statement_diag(statement, result, NULL);
}
const char *ir_lower_status_string(IrLowerStatus status){
    switch (status){
    case IR_LOWER_OK: return "ok";
    case IR_LOWER_INVALID_AST: return "invalid AST";
    case IR_LOWER_UNSUPPORTED: return "unsupported construct";
    case IR_LOWER_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid AST";
}
