/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdio.h>
#include "ast_print.h"
#include "noll_types.h"

static int precedence(const Expr *expr){
    if (!expr) return 0;
    switch (expr->kind){
    case EXPR_NUMBER:
    case EXPR_BOOL:
    case EXPR_NULL:
    case EXPR_CHAR:
    case EXPR_STRING:
    case EXPR_SYMBOL:
    case EXPR_CALL:
        return 6;
    case EXPR_INDEX:
    case EXPR_ARRAY_INIT:
        return 6;
    case EXPR_UNARY:
        return 5;
    case EXPR_BINARY:
        switch (expr->as.binary.op){
        case BINARY_OR:
            return 0;
        case BINARY_AND:
            return 1;
        case BINARY_EQ:
        case BINARY_NE:
        case BINARY_LT:
        case BINARY_LE:
        case BINARY_GT:
        case BINARY_GE:
            return 2;
        case BINARY_ADD:
        case BINARY_SUB:
            return 3;
        case BINARY_MUL:
        case BINARY_DIV:
        case BINARY_MOD:
            return 4;
        case BINARY_POW:
            return 6;
        }
    }
    return 0;
}

static const char *binary_operator(BinaryOp op){
    switch (op){
    case BINARY_ADD: return "+";
    case BINARY_SUB: return "-";
    case BINARY_MUL: return "*";
    case BINARY_DIV: return "/";
    case BINARY_MOD: return "%";
    case BINARY_POW: return "^";
    case BINARY_EQ: return "==";
    case BINARY_NE: return "!=";
    case BINARY_LT: return "<";
    case BINARY_LE: return "<=";
    case BINARY_GT: return ">";
    case BINARY_GE: return ">=";
    case BINARY_AND: return "&&";
    case BINARY_OR: return "||";
    }
    return "?";
}

static void print_node(FILE *stream, const Expr *expr, int parent_precedence, int right_child, BinaryOp parent_op){
    if (!expr) return;
    int current_precedence = precedence(expr);
    int parentheses = current_precedence < parent_precedence;
    if (current_precedence == parent_precedence && parent_precedence > 0){
        if (parent_op == BINARY_POW)
            parentheses = !right_child;
        else
            parentheses = right_child;
    }
    if (parentheses) fputc('(', stream);
    switch (expr->kind){
    case EXPR_NUMBER:
        fputs(expr->as.number.lexeme, stream);
        break;
    case EXPR_BOOL:
        fputs(expr->as.boolean.value ? "true" : "false", stream);
        break;
    case EXPR_NULL:
        fputs("null", stream);
        break;
    case EXPR_TRY:
        print_node(stream, expr->as.try_expr.operand, current_precedence, 0, BINARY_ADD);
        fputc('?', stream);
        break;
    case EXPR_VARIANT_CTOR: {
        const NollNominal *entry = noll_types_nominal(expr->as.variant_ctor.nominal_id);
        fprintf(stream, "%s.%s(", entry && entry->name ? entry->name : "?", expr->as.variant_ctor.variant);
        for (size_t i = 0; i < expr->as.variant_ctor.argument_count; i++){
            if (i) fputs(", ", stream);
            print_node(stream, expr->as.variant_ctor.arguments[i], 0, 0, BINARY_ADD);
        }
        fputc(')', stream);
        break;
    }
    case EXPR_MATCH: {
        fputs("match ", stream);
        print_node(stream, expr->as.match.scrutinee, 0, 0, BINARY_ADD);
        fputs(" { ", stream);
        for (size_t a = 0; a < expr->as.match.arm_count; a++){
            const MatchArm *arm = &expr->as.match.arms[a];
            if (a) fputs(", ", stream);
            if (arm->wildcard){
                fputc('_', stream);
            } else {
                const NollNominal *entry = noll_types_nominal(arm->nominal_id);
                fprintf(stream, "%s.%s", entry && entry->name ? entry->name : "?", arm->variant);
                if (arm->binding_count){
                    fputc('(', stream);
                    for (size_t b = 0; b < arm->binding_count; b++){
                        if (b) fputs(", ", stream);
                        fputs(arm->bindings[b], stream);
                    }
                    fputc(')', stream);
                }
            }
            fputs(" => ", stream);
            print_node(stream, arm->result, 0, 0, BINARY_ADD);
        }
        fputs(" }", stream);
        break;
    }
    case EXPR_CHAR: {
        unsigned char c = expr->as.character.value;
        fputc('\'', stream);
        if (c == '\n') fputs("\\n", stream);
        else if (c == '\r') fputs("\\r", stream);
        else if (c == '\t') fputs("\\t", stream);
        else if (c == '\\') fputs("\\\\", stream);
        else if (c == '\'') fputs("\\'", stream);
        else if (c >= 32 && c < 127) fputc(c, stream);
        else fprintf(stream, "\\x%02x", c);
        fputc('\'', stream);
        break;
    }
    case EXPR_STRING:
        fputc('"', stream);
        for (size_t i = 0; i < expr->as.str.length; i++){
            unsigned char c = (unsigned char)expr->as.str.bytes[i];
            if (c == '\n') fputs("\\n", stream);
            else if (c == '\r') fputs("\\r", stream);
            else if (c == '\t') fputs("\\t", stream);
            else if (c == '\\') fputs("\\\\", stream);
            else if (c == '"') fputs("\\\"", stream);
            else if (c >= 32 && c < 127) fputc(c, stream);
            else fprintf(stream, "\\x%02x", c);
        }
        fputc('"', stream);
        break;
    case EXPR_FIELD:
        print_node(stream, expr->as.field.base, current_precedence, 0, BINARY_ADD);
        fputc('.', stream);
        fputs(expr->as.field.field ? expr->as.field.field : "", stream);
        break;
    case EXPR_STRUCT_INIT: {
        const NollNominal *entry = noll_types_nominal(expr->as.struct_init.nominal_id);
        fprintf(stream, "%s { ", entry && entry->name ? entry->name : "?");
        for (size_t i = 0; i < expr->as.struct_init.field_count; i++){
            if (i) fputs(", ", stream);
            fprintf(stream, "%s: ", expr->as.struct_init.field_names[i] ? expr->as.struct_init.field_names[i] : "");
            print_node(stream, expr->as.struct_init.values[i], 0, 0, BINARY_ADD);
        }
        fputs(" }", stream);
        break;
    }
    case EXPR_SIZEOF: {
        char typebuf[128];
        noll_type_ref_format(expr->as.type_size.type, typebuf, sizeof(typebuf));
        fprintf(stream, "%s(%s", expr->as.type_size.mode == 0 ? "sizeof" : expr->as.type_size.mode == 1 ? "alignof" : "offsetof", typebuf);
        if (expr->as.type_size.field_name)
            fprintf(stream, ", %s", expr->as.type_size.field_name);
        fputc(')', stream);
        break;
    }
    case EXPR_INDEX:
        print_node(stream, expr->as.index.base, current_precedence, 0, BINARY_ADD);
        fputc('[', stream);
        print_node(stream, expr->as.index.index, 0, 0, BINARY_ADD);
        fputc(']', stream);
        break;
    case EXPR_ARRAY_INIT:
        fputc('[', stream);
        for (size_t i = 0; i < expr->as.array_init.element_count; i++){
            if (i) fputs(", ", stream);
            print_node(stream, expr->as.array_init.elements[i], 0, 0, BINARY_ADD);
        }
        fputc(']', stream);
        break;
    case EXPR_SYMBOL:
        fputs(expr->as.symbol.name, stream);
        break;
    case EXPR_UNARY:
        fputc(expr->as.unary.op == UNARY_NEGATIVE ? '-' : expr->as.unary.op == UNARY_NOT ? '!' : expr->as.unary.op == UNARY_DEREF ? '*' : expr->as.unary.op == UNARY_ADDR ? '&' : '+', stream);
        print_node(stream, expr->as.unary.operand, current_precedence, 0, BINARY_ADD);
        break;
    case EXPR_BINARY:
        print_node(stream, expr->as.binary.left, current_precedence, 0, expr->as.binary.op);
        fprintf(stream, " %s ", binary_operator(expr->as.binary.op));
        print_node(stream, expr->as.binary.right, current_precedence, 1, expr->as.binary.op);
        break;
    case EXPR_CALL:
        fputs(expr->as.call.name, stream);
        fputc('(', stream);
        for (size_t i = 0; i < expr->as.call.argument_count; i++){
            if (i > 0) fputs(", ", stream);
            print_node(stream, expr->as.call.arguments[i], 0, 0, BINARY_ADD);
        }
        fputc(')', stream);
        break;
    }
    if (parentheses) fputc(')', stream);
}

void expr_print(FILE *stream, const Expr *expr){
    if (!stream || !expr) return;
    print_node(stream, expr, 0, 0, BINARY_ADD);
}

static void stmt_indent(FILE *stream, int depth){
    for (int i = 0; i < depth; i++)
        fputs("    ", stream);
}
static void print_params(FILE *stream, const Stmt *stmt){
    fputc('(', stream);
    for (size_t i = 0; i < stmt->as.function.parameter_count; i++){
        if (i) fputs(", ", stream);
        fprintf(stream, "%s", stmt->as.function.parameters[i] ? stmt->as.function.parameters[i] : "");
        if (stmt->as.function.parameter_types && !noll_type_ref_is_invalid(stmt->as.function.parameter_types[i])){
            char typebuf[256];
            noll_type_ref_format(stmt->as.function.parameter_types[i], typebuf, sizeof(typebuf));
            fprintf(stream, ": %s", typebuf);
        }
    }
    fputc(')', stream);
}
static void print_stmt_at(FILE *stream, const Stmt *stmt, int depth);
static void print_block_body(FILE *stream, const Stmt *body, int depth){
    if (!body || body->kind != STMT_BLOCK){
        fputc(' ', stream);
        print_stmt_at(stream, body, depth);
        return;
    }
    fputs(" {\n", stream);
    for (size_t i = 0; i < body->as.block.statement_count; i++){
        stmt_indent(stream, depth + 1);
        print_stmt_at(stream, body->as.block.statements[i], depth + 1);
        fputc('\n', stream);
    }
    stmt_indent(stream, depth);
    fputc('}', stream);
}
static void print_stmt_at(FILE *stream, const Stmt *stmt, int depth){
    if (!stmt)
        return;
    if (stmt->is_import){
        if (stmt->import_path){
            if (stmt->import_alias)
                fprintf(stream, "import \"%s\" as %s;", stmt->import_path, stmt->import_alias);
            else
                fprintf(stream, "import \"%s\";", stmt->import_path);
        }
        return;
    }
    switch (stmt->kind){
    case STMT_BLOCK:
        fputs("{\n", stream);
        for (size_t i = 0; i < stmt->as.block.statement_count; i++){
            stmt_indent(stream, depth + 1);
            print_stmt_at(stream, stmt->as.block.statements[i], depth + 1);
            fputc('\n', stream);
        }
        stmt_indent(stream, depth);
        fputc('}', stream);
        break;
    case STMT_EXPRESSION:
        expr_print(stream, stmt->as.expression);
        fputs(";", stream);
        break;
    case STMT_LET:
        if (stmt->is_pub)
            fputs("pub ", stream);
        fprintf(stream, "let %s", stmt->as.let.name ? stmt->as.let.name : "");
        if (!noll_type_ref_is_invalid(stmt->as.let.type)){
            char typebuf[256];
            noll_type_ref_format(stmt->as.let.type, typebuf, sizeof(typebuf));
            fprintf(stream, ": %s", typebuf);
        }
        fputs(" = ", stream);
        if (stmt->as.let.initializer)
            expr_print(stream, stmt->as.let.initializer);
        fputs(";", stream);
        break;
    case STMT_FUNCTION:
        if (stmt->is_pub)
            fputs("pub ", stream);
        fprintf(stream, "fn %s", stmt->as.function.name ? stmt->as.function.name : "");
        print_params(stream, stmt);
        if (!noll_type_ref_is_invalid(stmt->as.function.return_type)){
            char typebuf[256];
            noll_type_ref_format(stmt->as.function.return_type, typebuf, sizeof(typebuf));
            fprintf(stream, " -> %s", typebuf);
        }
        print_block_body(stream, stmt->as.function.body, depth);
        break;
    case STMT_EXTERN:
        if (stmt->is_pub)
            fputs("pub ", stream);
        fprintf(stream, "extern \"C\" fn %s", stmt->as.function.name ? stmt->as.function.name : "");
        print_params(stream, stmt);
        if (!noll_type_ref_is_invalid(stmt->as.function.return_type)){
            char typebuf[256];
            noll_type_ref_format(stmt->as.function.return_type, typebuf, sizeof(typebuf));
            fprintf(stream, " -> %s", typebuf);
        }
        fputc(';', stream);
        break;
    case STMT_AGGREGATE: {
        const NollNominal *entry = noll_types_nominal(stmt->as.aggregate.nominal_id);
        if (stmt->is_pub)
            fputs("pub ", stream);
        fprintf(stream, "%s %s", stmt->as.aggregate.is_union ? "union" : stmt->as.aggregate.is_enum ? "enum" : "struct",
                stmt->as.aggregate.name ? stmt->as.aggregate.name : "");
        if (stmt->as.aggregate.is_enum)
            fprintf(stream, ": %s", noll_type_name(stmt->as.aggregate.underlying));
        if (entry && entry->field_count){
            fputs(" {\n", stream);
            for (size_t i = 0; i < entry->field_count; i++){
                const NollField *field = &entry->fields[i];
                char typebuf[256];
                noll_type_ref_format(field->type, typebuf, sizeof(typebuf));
                stmt_indent(stream, depth + 1);
                if (entry->is_enum){
                    fprintf(stream, "%s", field->name ? field->name : "");
                    if (field->payload_count){
                        fputc('(', stream);
                        for (size_t pg = 0; pg < field->payload_count; pg++){
                            char pbuf[256];
                            noll_type_ref_format(field->payload_types[pg], pbuf, sizeof(pbuf));
                            fprintf(stream, "%s%s", pg ? ", " : "", pbuf);
                        }
                        fputc(')', stream);
                    }
                    if (field->discriminant)
                        fprintf(stream, " = %lld", (long long)field->discriminant);
                    fputs(",\n", stream);
                } else {
                    fprintf(stream, "%s: %s,\n", field->name ? field->name : "", typebuf);
                }
            }
            stmt_indent(stream, depth);
            fputc('}', stream);
        } else {
            fputs(" {}", stream);
        }
        break;
    }
    case STMT_IF:
        fputs("if ", stream);
        expr_print(stream, stmt->as.if_statement.condition);
        print_block_body(stream, stmt->as.if_statement.then_branch, depth);
        if (stmt->as.if_statement.else_branch){
            fputs(" else", stream);
            print_block_body(stream, stmt->as.if_statement.else_branch, depth);
        }
        break;
    case STMT_WHILE:
        fputs("while ", stream);
        expr_print(stream, stmt->as.while_statement.condition);
        print_block_body(stream, stmt->as.while_statement.body, depth);
        break;
    case STMT_FOR:
        fputs("for (", stream);
        if (stmt->as.for_statement.init)
            print_stmt_at(stream, stmt->as.for_statement.init, depth);
        fputc(';', stream);
        if (stmt->as.for_statement.condition){
            fputc(' ', stream);
            expr_print(stream, stmt->as.for_statement.condition);
            fputc(' ', stream);
        }
        fputc(';', stream);
        if (stmt->as.for_statement.step){
            fputc(' ', stream);
            print_stmt_at(stream, stmt->as.for_statement.step, depth);
            fputc(' ', stream);
        }
        fputs(") ", stream);
        print_block_body(stream, stmt->as.for_statement.body, depth);
        break;
    case STMT_ASSIGN:
        fprintf(stream, "%s = ", stmt->as.assign.name ? stmt->as.assign.name : "");
        expr_print(stream, stmt->as.assign.value);
        fputs(";", stream);
        break;
    case STMT_ASSIGN_DEREF:
        fputc('*', stream);
        expr_print(stream, stmt->as.assign_deref.pointer);
        fputs(" = ", stream);
        expr_print(stream, stmt->as.assign_deref.value);
        fputs(";", stream);
        break;
    case STMT_ASSIGN_INDEX:
        expr_print(stream, stmt->as.assign_index.base);
        fputc('[', stream);
        expr_print(stream, stmt->as.assign_index.index);
        fputs("] = ", stream);
        expr_print(stream, stmt->as.assign_index.value);
        fputs(";", stream);
        break;
    case STMT_ASSIGN_FIELD:
        expr_print(stream, stmt->as.assign_field.base);
        fprintf(stream, ".%s = ", stmt->as.assign_field.field ? stmt->as.assign_field.field : "");
        expr_print(stream, stmt->as.assign_field.value);
        fputs(";", stream);
        break;
    case STMT_RETURN:
        fputs("return", stream);
        if (stmt->as.return_statement.value){
            fputc(' ', stream);
            expr_print(stream, stmt->as.return_statement.value);
        }
        fputs(";", stream);
        break;
    case STMT_BREAK:
        fputs("break;", stream);
        break;
    case STMT_CONTINUE:
        fputs("continue;", stream);
        break;
    case STMT_DEFER:
        fputs("defer ", stream);
        print_stmt_at(stream, stmt->as.defer_stmt.stmt, depth);
        break;
    default:
        fputs("/* stmt */", stream);
        break;
    }
}
void stmt_print(FILE *stream, const Stmt *stmt){
    if (!stream || !stmt)
        return;
    print_stmt_at(stream, stmt, 0);
}
