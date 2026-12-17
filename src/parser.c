/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _DEFAULT_SOURCE 1
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include "parser.h"
#include "noll_types.h"

static void advance(Parser *parser){
    parser->current = lexer_next_token(parser->lexer);
}

static int check(Parser *parser, TokenKind kind){
    return parser->current.kind == kind;
}

static int match(Parser *parser, TokenKind kind){
    if (!check(parser, kind))
        return 0;
    advance(parser);
    return 1;
}

void parser_init(Parser *parser, Lexer *lexer){
    noll_types_reset();
    memset(parser, 0, sizeof(*parser));
    parser->lexer = lexer;
    parser->error_line = 0;
    parser->error_column = 0;
    parser->error_message = NULL;
    parser->error_buffer[0] = '\0';
    parser->base_dir = NULL;
    parser->imports = calloc(1, sizeof(*parser->imports));
    advance(parser);
}
static int import_stack_push(ImportStack *stack, const char *canonical){
    if (stack->depth == stack->capacity){
        size_t next = stack->capacity ? stack->capacity * 2 : 8;
        char **items = realloc(stack->paths, next * sizeof(*items));
        if (!items)
            return 0;
        stack->paths = items;
        stack->capacity = next;
    }
    size_t length = strlen(canonical);
    char *copy = malloc(length + 1);
    if (!copy)
        return 0;
    memcpy(copy, canonical, length + 1);
    stack->paths[stack->depth++] = copy;
    return 1;
}
static int import_stack_contains(const ImportStack *stack, const char *canonical){
    for (size_t i = 0; i < stack->depth; i++){
        if (strcmp(stack->paths[i], canonical) == 0)
            return 1;
    }
    return 0;
}
static void import_stack_pop(ImportStack *stack){
    if (stack->depth){
        free(stack->paths[--stack->depth]);
    }
}
static char *dup_range(const char *start, size_t length){
    char *copy = malloc(length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, start, length);
    copy[length] = '\0';
    return copy;
}
static char *join_path(const char *dir, const char *path){
    if (!dir || !dir[0] || path[0] == '/')
        return dup_range(path, strlen(path));
    size_t dlen = strlen(dir);
    size_t plen = strlen(path);
    char *joined = malloc(dlen + 1 + plen + 1);
    if (!joined)
        return NULL;
    memcpy(joined, dir, dlen);
    joined[dlen] = '/';
    memcpy(joined + dlen + 1, path, plen + 1);
    return joined;
}
static char *canonical_path(const char *path){
    char buffer[PATH_MAX];
    if (realpath(path, buffer))
        return dup_range(buffer, strlen(buffer));
    return dup_range(path, strlen(path));
}
static char *read_whole_file(const char *path){
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    size_t capacity = 4096;
    size_t length = 0;
    char *buffer = malloc(capacity);
    if (!buffer){
        fclose(file);
        return NULL;
    }
    for (;;){
        if (length == capacity){
            size_t next = capacity * 2;
            char *grown = realloc(buffer, next);
            if (!grown){
                free(buffer);
                fclose(file);
                return NULL;
            }
            buffer = grown;
            capacity = next;
        }
        size_t read = fread(buffer + length, 1, capacity - length, file);
        length += read;
        if (read == 0)
            break;
    }
    fclose(file);
    if (length == capacity){
        char *grown = realloc(buffer, length + 1);
        if (!grown){
            free(buffer);
            return NULL;
        }
        buffer = grown;
    }
    buffer[length] = '\0';
    return buffer;
}
void parser_use_base_dir(Parser *parser, const char *input_path){
    if (!parser || !input_path)
        return;
    const char *slash = strrchr(input_path, '/');
    free(parser->base_dir);
    parser->base_dir = slash ? dup_range(input_path, (size_t)(slash - input_path)) : dup_range(".", 1);
    if (parser->imports){
        char *canonical = canonical_path(input_path);
        if (canonical){
            if (!import_stack_contains(parser->imports, canonical))
                import_stack_push(parser->imports, canonical);
            free(canonical);
        }
    }
}
static void set_error(Parser *parser, const char *message){
    if (!parser->error_message){
        parser->error_message = message;
        parser->error_line = parser->current.line;
        parser->error_column = parser->current.column;
    }
}
static void set_error_expected(Parser *parser, const char *expected){
    if (parser->error_message)
        return;
    if (parser->current.kind == TOKEN_EOF){
        snprintf(parser->error_buffer, sizeof(parser->error_buffer), "expected %s but found end of input", expected);
    } else {
        size_t length = parser->current.length;
        if (length > 24)
            length = 24;
        snprintf(parser->error_buffer, sizeof(parser->error_buffer), "expected %s but found '%.*s'", expected, (int)length, parser->current.start);
    }
    parser->error_message = parser->error_buffer;
    parser->error_line = parser->current.line;
    parser->error_column = parser->current.column;
}
static Expr *located_expr(Expr *expr, Token token){
    if (expr){
        expr->line = token.line;
        expr->column = token.column;
    }
    return expr;
}
static Stmt *located_stmt(Stmt *stmt, Token token){
    if (stmt){
        stmt->line = token.line;
        stmt->column = token.column;
    }
    return stmt;
}

static Expr *parse_primary(Parser *parser);
static int parse_type_ref(Parser *parser, NollTypeRef *out);
static Stmt *parse_block(Parser *parser);
static Expr *parse_power(Parser *parser);
static Expr *parse_unary(Parser *parser);
static Expr *parse_factor(Parser *parser);
static Expr *parse_additive(Parser *parser);
static Expr *parse_comparison(Parser *parser);
static Expr *parse_and(Parser *parser);
static Expr *parse_or(Parser *parser);

static void parser_add_module_alias(Parser *parser, const char *alias){
    if (!parser || !alias || !alias[0])
        return;
    size_t len = strlen(alias);
    if (len >= sizeof(parser->module_aliases[0]))
        return;
    for (size_t i = 0; i < parser->module_alias_count; i++){
        if (strcmp(parser->module_aliases[i], alias) == 0)
            return;
    }
    if (parser->module_alias_count < 64){
        memcpy(parser->module_aliases[parser->module_alias_count], alias, len + 1);
        parser->module_alias_count++;
    }
}
static int parser_has_module_alias(const Parser *parser, const char *name, size_t len){
    if (!parser || !name || !len)
        return 0;
    for (size_t i = 0; i < parser->module_alias_count; i++){
        if (strlen(parser->module_aliases[i]) == len &&
            memcmp(parser->module_aliases[i], name, len) == 0)
            return 1;
    }
    return 0;
}
static int parser_resolve_nominal(Parser *parser, const char *name, size_t len, int is_definition){
    if (!parser || !name || !len)
        return -1;
    if (parser->module_prefix && parser->module_prefix[0] && memchr(name, '.', len) == NULL){
        size_t plen = strlen(parser->module_prefix);
        char *prefixed = malloc(plen + 1 + len + 1);
        if (!prefixed)
            return -1;
        memcpy(prefixed, parser->module_prefix, plen);
        prefixed[plen] = '.';
        memcpy(prefixed + plen + 1, name, len);
        prefixed[plen + 1 + len] = '\0';
        int id;
        if (is_definition){
            id = noll_types_find_or_create(prefixed, plen + 1 + len);
        } else {
            id = noll_types_find(prefixed, plen + 1 + len);
            if (id < 0){
                int global_id = noll_types_find(name, len);
                const NollNominal *entry = global_id >= 0 ? noll_types_nominal(global_id) : NULL;
                if (entry && entry->defined)
                    id = global_id;
                else
                    id = noll_types_find_or_create(prefixed, plen + 1 + len);
            }
        }
        free(prefixed);
        return id;
    }
    return noll_types_find_or_create(name, len);
}
static int parser_find_nominal(Parser *parser, const char *name, size_t len){
    if (!parser || !name || !len)
        return -1;
    if (parser->module_prefix && parser->module_prefix[0] && memchr(name, '.', len) == NULL){
        size_t plen = strlen(parser->module_prefix);
        char *prefixed = malloc(plen + 1 + len + 1);
        if (prefixed){
            memcpy(prefixed, parser->module_prefix, plen);
            prefixed[plen] = '.';
            memcpy(prefixed + plen + 1, name, len);
            prefixed[plen + 1 + len] = '\0';
            int id = noll_types_find(prefixed, plen + 1 + len);
            free(prefixed);
            if (id >= 0)
                return id;
        }
    }
    return noll_types_find(name, len);
}
static int parse_nominal_type_id(Parser *parser, int *out_id){
    if (!check(parser, TOKEN_IDENT)){
        set_error_expected(parser, "type name");
        return 0;
    }
    Token name_token = parser->current;
    advance(parser);
    if (check(parser, TOKEN_DOT)){
        const char *src_tail = parser->current.start + parser->current.length;
        if (src_tail[0] != '.'){
            advance(parser);
            if (!check(parser, TOKEN_IDENT)){
                set_error_expected(parser, "type name after '.'");
                return 0;
            }
            Token member = parser->current;
            advance(parser);
            size_t total = name_token.length + 1 + member.length;
            char *qname = malloc(total + 1);
            if (!qname)
                return 0;
            memcpy(qname, name_token.start, name_token.length);
            qname[name_token.length] = '.';
            memcpy(qname + name_token.length + 1, member.start, member.length);
            qname[total] = '\0';
            int id = noll_types_find_or_create(qname, total);
            free(qname);
            if (id < 0)
                return 0;
            *out_id = id;
            return 1;
        }
    }
    int id = parser_resolve_nominal(parser, name_token.start, name_token.length, 0);
    if (id < 0)
        return 0;
    *out_id = id;
    return 1;
}
static Expr *parse_call(Parser *parser, Token name){
    Expr **arguments = NULL;
    size_t count = 0;
    if (!check(parser, TOKEN_RPAREN)){
        while (1){
            Expr *arg = parser_parse_expression(parser);
            if (!arg)
                goto fail;
            if (count >= SIZE_MAX / sizeof(*arguments)){
                expr_free(arg);
                goto fail;
            }
            Expr **items = realloc(arguments, (count + 1) * sizeof(*arguments));
            if (!items){
                expr_free(arg);
                goto fail;
            }
            arguments = items;
            arguments[count++] = arg;
            if (!match(parser, TOKEN_COMMA))
                break;
        }
    }
    if (!match(parser, TOKEN_RPAREN))
        goto fail;
    Expr *expr = located_expr(expr_call(name.start, name.length, arguments, count), name);
    if (!expr)
        goto fail;
    return expr;
fail:
    set_error_expected(parser, "')'");
    for (size_t i = 0; i < count; i++)
        expr_free(arguments[i]);
    free(arguments);
    return NULL;
}

static int hex_digit_value(char c){
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int decode_escape_byte(const char *text, size_t length, size_t *pos){
    /* text[*pos] is just past the backslash. Returns the byte or -1. */
    if (*pos >= length)
        return -1;
    char esc = text[*pos];
    *pos += 1;
    switch (esc){
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    case '\\': return '\\';
    case '"': return '"';
    case '\'': return '\'';
    case '0': return 0;
    case 'x': {
        if (*pos + 1 >= length)
            return -1;
        int hi = hex_digit_value(text[*pos]);
        int lo = hex_digit_value(text[*pos + 1]);
        if (hi < 0 || lo < 0)
            return -1;
        *pos += 2;
        return hi * 16 + lo;
    }
    }
    return -1;
}
static Expr *parse_char_literal(Token token){
    const char *text = token.start;
    size_t length = token.length;
    if (length < 3 || text[0] != '\'' || text[length - 1] != '\'')
        return NULL;
    size_t pos = 1;
    int value;
    if (text[pos] == '\\'){
        pos++;
        value = decode_escape_byte(text, length - 1, &pos);
        if (value < 0 || pos != length - 1)
            return NULL;
    } else {
        if (pos != length - 2)
            return NULL;
        value = (unsigned char)text[pos];
    }
    return located_expr(expr_char((unsigned char)value), token);
}
static Expr *parse_string_literal(Token token){
    const char *text = token.start;
    size_t length = token.length;
    if (length < 2 || text[0] != '"' || text[length - 1] != '"')
        return NULL;
    size_t inner = length - 2;
    char *bytes = malloc(inner + 1);
    if (!bytes)
        return NULL;
    size_t pos = 1;
    size_t out = 0;
    while (pos < length - 1){
        if (text[pos] == '\\'){
            pos++;
            int byte = decode_escape_byte(text, length - 1, &pos);
            if (byte < 0){
                free(bytes);
                return NULL;
            }
            bytes[out++] = (char)byte;
        } else {
            bytes[out++] = text[pos++];
        }
    }
    Expr *expr = located_expr(expr_string(bytes, out), token);
    free(bytes);
    return expr;
}
static Expr *parse_match_expr(Parser *parser, Token token){
    Expr *scrutinee = parser_parse_expression(parser);
    if (!scrutinee)
        return NULL;
    if (!match(parser, TOKEN_LBRACE)){
        set_error_expected(parser, "'{'");
        expr_free(scrutinee);
        return NULL;
    }
    MatchArm *arms = NULL;
    size_t count = 0;
    while (!check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_EOF)){
        MatchArm arm;
        memset(&arm, 0, sizeof(arm));
        arm.nominal_id = -1;
        if (check(parser, TOKEN_IDENT) && parser->current.length == 1 &&
            parser->current.start[0] == '_'){
            advance(parser);
            arm.wildcard = 1;
        } else {
            if (!check(parser, TOKEN_IDENT)){
                set_error_expected(parser, "match pattern");
                goto fail;
            }
            Token enum_token = parser->current;
            advance(parser);
            if (!match(parser, TOKEN_DOT) || !check(parser, TOKEN_IDENT)){
                set_error_expected(parser, "'.' and variant name");
                goto fail;
            }
            Token second_token = parser->current;
            advance(parser);
            Token variant_token;
            if (match(parser, TOKEN_DOT)){
                if (!check(parser, TOKEN_IDENT)){
                    set_error_expected(parser, "variant name");
                    goto fail;
                }
                variant_token = parser->current;
                advance(parser);
                size_t total = enum_token.length + 1 + second_token.length;
                char *qname = malloc(total + 1);
                if (!qname)
                    goto fail;
                memcpy(qname, enum_token.start, enum_token.length);
                qname[enum_token.length] = '.';
                memcpy(qname + enum_token.length + 1, second_token.start, second_token.length);
                qname[total] = '\0';
                arm.nominal_id = noll_types_find_or_create(qname, total);
                free(qname);
            } else {
                variant_token = second_token;
                arm.nominal_id = parser_resolve_nominal(parser, enum_token.start, enum_token.length, 0);
            }
            if (arm.nominal_id < 0)
                goto fail;
            arm.variant = malloc(variant_token.length + 1);
            if (!arm.variant)
                goto fail;
            memcpy(arm.variant, variant_token.start, variant_token.length);
            arm.variant[variant_token.length] = '\0';
            if (match(parser, TOKEN_LPAREN) && !check(parser, TOKEN_RPAREN)){
                while (1){
                    if (!check(parser, TOKEN_IDENT)){
                        set_error_expected(parser, "binding name");
                        free(arm.variant);
                        goto fail;
                    }
                    Token binding_token = parser->current;
                    advance(parser);
                    char *binding = malloc(binding_token.length + 1);
                    if (!binding){
                        free(arm.variant);
                        goto fail;
                    }
                    memcpy(binding, binding_token.start, binding_token.length);
                    binding[binding_token.length] = '\0';
                    char **items = realloc(arm.bindings, (arm.binding_count + 1) * sizeof(*items));
                    if (!items){
                        free(binding);
                        free(arm.variant);
                        goto fail;
                    }
                    arm.bindings = items;
                    arm.bindings[arm.binding_count++] = binding;
                    if (!match(parser, TOKEN_COMMA))
                        break;
                }
            }
            if (arm.binding_count && !match(parser, TOKEN_RPAREN)){
                /* bindings were parsed inside parens: the closing
                 * paren was not consumed when bindings exist and
                 * the token after the last binding is ')'. */
                free(arm.variant);
                goto fail;
            }
            if (!arm.binding_count && check(parser, TOKEN_RPAREN))
                advance(parser);
        }
        if (!match(parser, TOKEN_FATARROW)){
            set_error_expected(parser, "'=>'");
            free(arm.variant);
            for (size_t b = 0; b < arm.binding_count; b++)
                free(arm.bindings[b]);
            free(arm.bindings);
            goto fail;
        }
        arm.result = parser_parse_expression(parser);
        if (!arm.result){
            free(arm.variant);
            for (size_t b = 0; b < arm.binding_count; b++)
                free(arm.bindings[b]);
            free(arm.bindings);
            goto fail;
        }
        {
            MatchArm *items = realloc(arms, (count + 1) * sizeof(*items));
            if (!items){
                free(arm.variant);
                for (size_t b = 0; b < arm.binding_count; b++)
                    free(arm.bindings[b]);
                free(arm.bindings);
                expr_free(arm.result);
                goto fail;
            }
            arms = items;
            arms[count++] = arm;
        }
        if (!match(parser, TOKEN_COMMA))
            break;
    }
    if (!match(parser, TOKEN_RBRACE)){
        set_error_expected(parser, "'}'");
        goto fail;
    }
    {
        Expr *expr = located_expr(expr_match(scrutinee, arms, count), token);
        if (!expr)
            goto fail;
        return expr;
    }
fail:
    expr_free(scrutinee);
    for (size_t i = 0; i < count; i++){
        free(arms[i].variant);
        for (size_t b = 0; b < arms[i].binding_count; b++)
            free(arms[i].bindings[b]);
        free(arms[i].bindings);
        expr_free(arms[i].result);
    }
    free(arms);
    return NULL;
}
static Expr *parse_struct_init_expr(Parser *parser, int nominal_id, Token start_token){
    advance(parser);
    char **field_names = NULL;
    Expr **values = NULL;
    size_t count = 0;
    if (!check(parser, TOKEN_RBRACE)){
        while (1){
            if (!check(parser, TOKEN_IDENT))
                goto init_fail;
            Token field_token = parser->current;
            advance(parser);
            if (!match(parser, TOKEN_COLON))
                goto init_fail;
            Expr *value = parser_parse_expression(parser);
            if (!value)
                goto init_fail;
            char *field_name = malloc(field_token.length + 1);
            if (!field_name){
                expr_free(value);
                goto init_fail;
            }
            memcpy(field_name, field_token.start, field_token.length);
            field_name[field_token.length] = '\0';
            char **name_items = realloc(field_names, (count + 1) * sizeof(*field_names));
            Expr **value_items = name_items ? realloc(values, (count + 1) * sizeof(*values)) : NULL;
            if (!name_items || !value_items){
                free(field_name);
                expr_free(value);
                free(name_items ? name_items : field_names);
                goto init_fail;
            }
            field_names = name_items;
            values = value_items;
            field_names[count] = field_name;
            values[count] = value;
            count++;
            if (!match(parser, TOKEN_COMMA))
                break;
            if (check(parser, TOKEN_RBRACE))
                break;
        }
    }
    if (!match(parser, TOKEN_RBRACE))
        goto init_fail;
    return located_expr(expr_struct_init(nominal_id, field_names, values, count), start_token);
init_fail:
    set_error_expected(parser, "'}'");
    for (size_t i = 0; i < count; i++){
        free(field_names[i]);
        expr_free(values[i]);
    }
    free(field_names);
    free(values);
    return NULL;
}
static Expr *parse_primary(Parser *parser){
    Token token = parser->current;
    if (match(parser, TOKEN_NUMBER))
        return located_expr(expr_number(token.start, token.length), token);
    if (match(parser, TOKEN_NULL))
        return located_expr(expr_null(), token);
    if (check(parser, TOKEN_CHARLIT)){
        advance(parser);
        Expr *expr = parse_char_literal(token);
        if (!expr)
            set_error(parser, "invalid character literal");
        return expr;
    }
    if (check(parser, TOKEN_STRING)){
        advance(parser);
        Expr *expr = parse_string_literal(token);
        if (!expr)
            set_error(parser, "invalid string literal");
        return expr;
    }
    if (match(parser, TOKEN_TRUE))
        return located_expr(expr_bool(1), token);
    if (match(parser, TOKEN_FALSE))
        return located_expr(expr_bool(0), token);
    if (check(parser, TOKEN_MATCH)){
        advance(parser);
        return parse_match_expr(parser, token);
    }
    if (match(parser, TOKEN_IDENT)){
        /* Layout inspection forms: sizeof(T), alignof(T), offsetof(T, f). */
        {
            int mode = -1;
            if (token.length == 6 && memcmp(token.start, "sizeof", 6) == 0)
                mode = 0;
            else if (token.length == 7 && memcmp(token.start, "alignof", 7) == 0)
                mode = 1;
            else if (token.length == 8 && memcmp(token.start, "offsetof", 8) == 0)
                mode = 2;
            if (mode >= 0 && check(parser, TOKEN_LPAREN)){
                advance(parser);
                NollTypeRef query_type = noll_type_ref_scalar(NOLL_TYPE_INVALID);
                if (!parse_type_ref(parser, &query_type))
                    return NULL;
                Token field_token;
                const char *field_name = NULL;
                size_t field_length = 0;
                if (mode == 2){
                    if (!match(parser, TOKEN_COMMA) || !check(parser, TOKEN_IDENT)){
                        set_error_expected(parser, "',' and field name");
                        return NULL;
                    }
                    field_token = parser->current;
                    field_name = field_token.start;
                    field_length = field_token.length;
                    advance(parser);
                }
                if (!match(parser, TOKEN_RPAREN)){
                    set_error_expected(parser, "')'");
                    return NULL;
                }
                return located_expr(expr_type_size(query_type, mode, field_name, field_length), token);
            }
        }
        if (match(parser, TOKEN_LPAREN))
            return parse_call(parser, token);
        /* Struct/union initialization: Name { f: e, ... } when Name
         * is a declared aggregate type. */
        {
            int nominal_id = parser_find_nominal(parser, token.start, token.length);
            const NollNominal *entry = nominal_id >= 0 ? noll_types_nominal(nominal_id) : NULL;
            if (entry && entry->defined && !entry->is_enum && check(parser, TOKEN_LBRACE))
                return parse_struct_init_expr(parser, nominal_id, token);
        }
        return located_expr(expr_symbol(token.start, token.length), token);
    }
    if (match(parser, TOKEN_LBRACKET)){
        Expr **elements = NULL;
        size_t count = 0;
        if (!check(parser, TOKEN_RBRACKET)){
            while (1){
                Expr *element = parser_parse_expression(parser);
                if (!element)
                    goto array_fail;
                Expr **items = realloc(elements, (count + 1) * sizeof(*elements));
                if (!items){
                    expr_free(element);
                    goto array_fail;
                }
                elements = items;
                elements[count++] = element;
                if (!match(parser, TOKEN_COMMA))
                    break;
            }
        }
        if (!match(parser, TOKEN_RBRACKET))
            goto array_fail;
        return located_expr(expr_array_init(elements, count), token);
    array_fail:
        set_error_expected(parser, "']'");
        for (size_t i = 0; i < count; i++)
            expr_free(elements[i]);
        free(elements);
        return NULL;
    }
    if (match(parser, TOKEN_LPAREN)){
        Expr *expr = parser_parse_expression(parser);
        if (!expr || !match(parser, TOKEN_RPAREN)){
            set_error_expected(parser, "')'");
            expr_free(expr);
            return NULL;
        }
        return expr;
    }
    set_error_expected(parser, "expression");
    return NULL;
}

static Expr *parse_postfix(Parser *parser){
    Expr *base = parse_primary(parser);
    if (!base)
        return NULL;
    while (check(parser, TOKEN_LBRACKET) || check(parser, TOKEN_DOT) || check(parser, TOKEN_QUESTION)){
        if (check(parser, TOKEN_QUESTION)){
            Token question = parser->current;
            advance(parser);
            Expr *wrapped = located_expr(expr_try(base), question);
            if (!wrapped){
                expr_free(base);
                return NULL;
            }
            base = wrapped;
            continue;
        }
        if (check(parser, TOKEN_DOT)){
            /* '..' range operator: if the token after this dot is
             * another dot (or DOTDOT follows), stop postfix parsing
             * so the range parser sees the separator. We peek by
             * saving lexer state through a clone-free lookahead:
             * the lexer cursor position is in parser->lexer. */
            {
                const char *src_tail = parser->current.start + parser->current.length;
                if (src_tail[0] == '.')
                    break;
            }
            Token dot = parser->current;
            advance(parser);
            if (!check(parser, TOKEN_IDENT)){
                set_error_expected(parser, "field name");
                expr_free(base);
                return NULL;
            }
            Token field_token = parser->current;
            advance(parser);
            if (check(parser, TOKEN_LPAREN)){
                int ctor_nominal = -1;
                if (base->kind == EXPR_SYMBOL && base->as.symbol.name)
                    ctor_nominal = parser_find_nominal(parser, base->as.symbol.name, strlen(base->as.symbol.name));
                else if (base->kind == EXPR_FIELD && base->as.field.base &&
                         base->as.field.base->kind == EXPR_SYMBOL &&
                         base->as.field.base->as.symbol.name && base->as.field.field){
                    const char *mod = base->as.field.base->as.symbol.name;
                    const char *mem = base->as.field.field;
                    size_t mlen = strlen(mod);
                    size_t flen = strlen(mem);
                    char *qname = malloc(mlen + 1 + flen + 1);
                    if (qname){
                        memcpy(qname, mod, mlen);
                        qname[mlen] = '.';
                        memcpy(qname + mlen + 1, mem, flen + 1);
                        ctor_nominal = noll_types_find(qname, mlen + 1 + flen);
                        free(qname);
                    }
                }
                const NollNominal *ctor_entry = ctor_nominal >= 0 ? noll_types_nominal(ctor_nominal) : NULL;
                if (ctor_entry && ctor_entry->is_enum){
                    advance(parser);
                    Expr **arguments = NULL;
                    size_t arg_count = 0;
                    int ok = 1;
                    if (!check(parser, TOKEN_RPAREN)){
                        while (1){
                            Expr *arg = parser_parse_expression(parser);
                            if (!arg){ ok = 0; break; }
                            Expr **items = realloc(arguments, (arg_count + 1) * sizeof(*items));
                            if (!items){ expr_free(arg); ok = 0; break; }
                            arguments = items;
                            arguments[arg_count++] = arg;
                            if (!match(parser, TOKEN_COMMA))
                                break;
                        }
                    }
                    if (!ok || !match(parser, TOKEN_RPAREN)){
                        for (size_t ai = 0; ai < arg_count; ai++)
                            expr_free(arguments[ai]);
                        free(arguments);
                        expr_free(base);
                        set_error_expected(parser, "')'");
                        return NULL;
                    }
                    Expr *ctor = located_expr(expr_variant_ctor(ctor_nominal, field_token.start, field_token.length, arguments, arg_count), dot);
                    expr_free(base);
                    if (!ctor){
                        for (size_t ai = 0; ai < arg_count; ai++)
                            expr_free(arguments[ai]);
                        free(arguments);
                        return NULL;
                    }
                    base = ctor;
                    continue;
                }
                if (base->kind == EXPR_SYMBOL && base->as.symbol.name &&
                    parser_has_module_alias(parser, base->as.symbol.name, strlen(base->as.symbol.name))){
                    const char *mod = base->as.symbol.name;
                    size_t mlen = strlen(mod);
                    char *qname = malloc(mlen + 1 + field_token.length + 1);
                    if (!qname){
                        expr_free(base);
                        return NULL;
                    }
                    memcpy(qname, mod, mlen);
                    qname[mlen] = '.';
                    memcpy(qname + mlen + 1, field_token.start, field_token.length);
                    qname[mlen + 1 + field_token.length] = '\0';
                    Token call_tok = field_token;
                    call_tok.start = qname;
                    call_tok.length = mlen + 1 + field_token.length;
                    advance(parser);
                    Expr *call_expr = parse_call(parser, call_tok);
                    if (call_expr){
                        call_expr->line = dot.line;
                        call_expr->column = dot.column;
                    }
                    free(qname);
                    expr_free(base);
                    if (!call_expr)
                        return NULL;
                    base = call_expr;
                    continue;
                }
            }
            if (check(parser, TOKEN_LBRACE) && base->kind == EXPR_SYMBOL && base->as.symbol.name &&
                parser_has_module_alias(parser, base->as.symbol.name, strlen(base->as.symbol.name))){
                const char *mod = base->as.symbol.name;
                size_t mlen = strlen(mod);
                char *qname = malloc(mlen + 1 + field_token.length + 1);
                if (qname){
                    memcpy(qname, mod, mlen);
                    qname[mlen] = '.';
                    memcpy(qname + mlen + 1, field_token.start, field_token.length);
                    qname[mlen + 1 + field_token.length] = '\0';
                    int nid = noll_types_find(qname, mlen + 1 + field_token.length);
                    free(qname);
                    const NollNominal *entry = nid >= 0 ? noll_types_nominal(nid) : NULL;
                    if (entry && entry->defined && !entry->is_enum){
                        Expr *init_expr = parse_struct_init_expr(parser, nid, dot);
                        expr_free(base);
                        if (!init_expr)
                            return NULL;
                        base = init_expr;
                        continue;
                    }
                }
            }
            Expr *fielded = located_expr(expr_field(base, field_token.start, field_token.length), dot);
            if (!fielded){
                expr_free(base);
                return NULL;
            }
            base = fielded;
            continue;
        }
        Token bracket = parser->current;
        advance(parser);
        Expr *index = parser_parse_expression(parser);
        if (!index || !match(parser, TOKEN_RBRACKET)){
            set_error_expected(parser, "']'");
            expr_free(base);
            expr_free(index);
            return NULL;
        }
        Expr *indexed = located_expr(expr_index(base, index), bracket);
        if (!indexed){
            expr_free(base);
            expr_free(index);
            return NULL;
        }
        base = indexed;
    }
    return base;
}
static Expr *parse_power(Parser *parser){
    Expr *left = parse_postfix(parser);
    if (!left)
        return NULL;
    Token operator = parser->current;
    if (!match(parser, TOKEN_CARET))
        return left;
    Expr *right = parse_unary(parser);
    if (!right){
        set_error_expected(parser, "expression");
        expr_free(left);
        return NULL;
    }
    Expr *expr = located_expr(expr_binary(BINARY_POW, left, right), operator);
    if (!expr){
        expr_free(left);
        expr_free(right);
    }
    return expr;
}

static Expr *parse_unary(Parser *parser){
    Token token = parser->current;
    UnaryOp op;
    if (match(parser, TOKEN_NOT))
        op = UNARY_NOT;
    else if (match(parser, TOKEN_AMP))
        op = UNARY_ADDR;
    else if (match(parser, TOKEN_STAR))
        op = UNARY_DEREF;
    else if (match(parser, TOKEN_PLUS))
        op = UNARY_POSITIVE;
    else if (match(parser, TOKEN_MINUS))
        op = UNARY_NEGATIVE;
    else
        return parse_power(parser);
    Expr *operand = parse_unary(parser);
    if (!operand){
        set_error_expected(parser, "expression");
        return NULL;
    }
    Expr *expr = located_expr(expr_unary(op, operand), token);
    if (!expr)
        expr_free(operand);
    return expr;
}

static Expr *parse_factor(Parser *parser){
    Expr *left = parse_unary(parser);
    if (!left)
        return NULL;
    while (check(parser, TOKEN_STAR) || check(parser, TOKEN_SLASH) || check(parser, TOKEN_PERCENT)){
        TokenKind op = parser->current.kind;
        Token operator = parser->current;
        advance(parser);
        Expr *right = parse_unary(parser);
        if (!right){
            set_error_expected(parser, "expression");
            expr_free(left);
            return NULL;
        }
        BinaryOp binary_op = (op == TOKEN_STAR) ? BINARY_MUL : op == TOKEN_SLASH ? BINARY_DIV : BINARY_MOD;
        Expr *expr = located_expr(expr_binary(binary_op, left, right), operator);
        if (!expr){
            expr_free(left);
            expr_free(right);
            return NULL;
        }
        left = expr;
    }
    return left;
}

/* Addition and subtraction */
static Expr *parse_additive(Parser *parser){
    Expr *left = parse_factor(parser);
    if (!left)
        return NULL;
    while (check(parser, TOKEN_PLUS) || check(parser, TOKEN_MINUS)){
        TokenKind op = parser->current.kind;
        Token operator = parser->current;
        advance(parser);
        Expr *right = parse_factor(parser);
        if (!right){
            set_error_expected(parser, "expression");
            expr_free(left);
            return NULL;
        }
        BinaryOp binary_op = (op == TOKEN_PLUS) ? BINARY_ADD : BINARY_SUB;
        Expr *expr = located_expr(expr_binary(binary_op, left, right), operator);
        if (!expr){
            expr_free(left);
            expr_free(right);
            return NULL;
        }
        left = expr;
    }
    return left;
}

/* Comparison operators: == != < <= > >= */
static Expr *parse_comparison(Parser *parser){
    Expr *left = parse_additive(parser);
    if (!left)
        return NULL;
    while (check(parser, TOKEN_EQ) || check(parser, TOKEN_NEQ) ||
           check(parser, TOKEN_LT) || check(parser, TOKEN_LE) ||
           check(parser, TOKEN_GT) || check(parser, TOKEN_GE)){
        TokenKind op = parser->current.kind;
        Token operator = parser->current;
        advance(parser);
        Expr *right = parse_additive(parser);
        if (!right){
            set_error_expected(parser, "expression");
            expr_free(left);
            return NULL;
        }
        BinaryOp binary_op;
        switch (op){
        case TOKEN_EQ:  binary_op = BINARY_EQ; break;
        case TOKEN_NEQ: binary_op = BINARY_NE; break;
        case TOKEN_LT:  binary_op = BINARY_LT; break;
        case TOKEN_LE:  binary_op = BINARY_LE; break;
        case TOKEN_GT:  binary_op = BINARY_GT; break;
        default:        binary_op = BINARY_GE; break;
        }
        Expr *expr = located_expr(expr_binary(binary_op, left, right), operator);
        if (!expr){
            expr_free(left);
            expr_free(right);
            return NULL;
        }
        left = expr;
    }
    return left;
}

/* Logical AND: binds tighter than OR, looser than comparisons */
static Expr *parse_and(Parser *parser){
    Expr *left = parse_comparison(parser);
    if (!left)
        return NULL;
    while (check(parser, TOKEN_AND)){
        Token operator = parser->current;
        advance(parser);
        Expr *right = parse_comparison(parser);
        if (!right){
            set_error_expected(parser, "expression");
            expr_free(left);
            return NULL;
        }
        Expr *expr = located_expr(expr_binary(BINARY_AND, left, right), operator);
        if (!expr){
            expr_free(left);
            expr_free(right);
            return NULL;
        }
        left = expr;
    }
    return left;
}

/* Logical OR: lowest precedence */
static Expr *parse_or(Parser *parser){
    Expr *left = parse_and(parser);
    if (!left)
        return NULL;
    while (check(parser, TOKEN_OR)){
        Token operator = parser->current;
        advance(parser);
        Expr *right = parse_and(parser);
        if (!right){
            set_error_expected(parser, "expression");
            expr_free(left);
            return NULL;
        }
        Expr *expr = located_expr(expr_binary(BINARY_OR, left, right), operator);
        if (!expr){
            expr_free(left);
            expr_free(right);
            return NULL;
        }
        left = expr;
    }
    return left;
}

Expr *parser_parse_expression(Parser *parser){
    return parse_or(parser);
}

static void free_parameters(char **parameters, size_t count){
    for (size_t i = 0; i < count; i++)
        free(parameters[i]);
    free(parameters);
}

static int parse_scalar_type_name(Parser *parser, NollType *out){
    if (!check(parser, TOKEN_IDENT)){
        set_error_expected(parser, "type name");
        return 0;
    }
    Token token = parser->current;
    NollType type = noll_type_from_name(token.start, token.length);
    if (type == NOLL_TYPE_INVALID){
        set_error_expected(parser, "built-in type name");
        return 0;
    }
    *out = type;
    advance(parser);
    return 1;
}
static int parse_func_type(Parser *parser, int is_extern, NollTypeRef *out){
    /* `fn` already consumed; parse `(T, ...) -> T`. */
    if (!match(parser, TOKEN_LPAREN)){
        set_error_expected(parser, "'(' in function type");
        return 0;
    }
    NollTypeRef *parameters = NULL;
    size_t count = 0;
    if (!check(parser, TOKEN_RPAREN)){
        while (1){
            NollTypeRef param = noll_type_ref_scalar(NOLL_TYPE_INVALID);
            if (!parse_type_ref(parser, &param))
                goto fail;
            NollTypeRef *items = realloc(parameters, (count + 1) * sizeof(*items));
            if (!items)
                goto fail;
            parameters = items;
            parameters[count++] = param;
            if (!match(parser, TOKEN_COMMA))
                break;
        }
    }
    if (!match(parser, TOKEN_RPAREN)){
        set_error_expected(parser, "')' in function type");
        goto fail;
    }
    {
        NollTypeRef return_type = noll_type_ref_scalar(NOLL_TYPE_VOID);
        if (match(parser, TOKEN_ARROW) && !parse_type_ref(parser, &return_type))
            goto fail;
        int signature_id = noll_types_func_register(parameters, count, return_type, is_extern);
        free(parameters);
        if (signature_id < 0){
            set_error_expected(parser, "function signature");
            return 0;
        }
        *out = noll_type_ref_func(signature_id);
        return 1;
    }
fail:
    free(parameters);
    return 0;
}
static int parse_type_ref(Parser *parser, NollTypeRef *out){
    if (check(parser, TOKEN_EXTERN)){
        advance(parser);
        if (!check(parser, TOKEN_STRING)){
            set_error_expected(parser, "string literal \"C\"");
            return 0;
        }
        Token linkage = parser->current;
        if (!(linkage.length == 3 && memcmp(linkage.start, "\"C\"", 3) == 0)){
            set_error_expected(parser, "\"C\" linkage");
            return 0;
        }
        advance(parser);
        if (!match(parser, TOKEN_FN)){
            set_error_expected(parser, "'fn'");
            return 0;
        }
        return parse_func_type(parser, 1, out);
    }
    if (match(parser, TOKEN_FN))
        return parse_func_type(parser, 0, out);
    if (match(parser, TOKEN_STAR)){
        int pointee_const = 0;
        if (check(parser, TOKEN_IDENT) && parser->current.length == 5 &&
            memcmp(parser->current.start, "const", 5) == 0){
            pointee_const = 1;
            advance(parser);
        }
        NollType pointee = NOLL_TYPE_INVALID;
        if (check(parser, TOKEN_IDENT)){
            NollType maybe = noll_type_from_name(parser->current.start, parser->current.length);
            if (maybe != NOLL_TYPE_INVALID){
                pointee = maybe;
                advance(parser);
                *out = noll_type_ref_pointer(pointee, pointee_const);
                return 1;
            }
            int nominal_id = -1;
            if (!parse_nominal_type_id(parser, &nominal_id))
                return 0;
            *out = noll_type_ref_pointer_nominal(nominal_id, pointee_const);
            return 1;
        }
        set_error_expected(parser, "type name");
        return 0;
    }
    if (match(parser, TOKEN_LBRACKET)){
        NollType element = NOLL_TYPE_INVALID;
        int elem_nominal = -1;
        if (check(parser, TOKEN_IDENT)){
            NollType maybe = noll_type_from_name(parser->current.start, parser->current.length);
            if (maybe != NOLL_TYPE_INVALID){
                element = maybe;
                advance(parser);
            } else {
                if (!parse_nominal_type_id(parser, &elem_nominal))
                    return 0;
            }
        } else {
            set_error_expected(parser, "type name");
            return 0;
        }
        if (!match(parser, TOKEN_SEMICOLON)){
            set_error_expected(parser, "';' in array type");
            return 0;
        }
        if (!check(parser, TOKEN_NUMBER)){
            set_error_expected(parser, "array length");
            return 0;
        }
        Token length_token = parser->current;
        size_t length = 0;
        int overflow = 0;
        for (size_t i = 0; i < length_token.length; i++){
            char ch = length_token.start[i];
            if (ch < '0' || ch > '9'){ overflow = 1; break; }
            unsigned digit = (unsigned)(ch - '0');
            if (length > (SIZE_MAX - digit) / 10)
                overflow = 1;
            else
                length = length * 10 + digit;
        }
        if (overflow){
            set_error_expected(parser, "array length");
            return 0;
        }
        advance(parser);
        if (!match(parser, TOKEN_RBRACKET)){
            set_error_expected(parser, "']' in array type");
            return 0;
        }
        *out = elem_nominal >= 0 ? noll_type_ref_array_nominal(elem_nominal, length) : noll_type_ref_array(element, length);
        return 1;
    }
    {
        NollType scalar = noll_type_from_name(parser->current.start, parser->current.length);
        if (scalar != NOLL_TYPE_INVALID){
            advance(parser);
            *out = noll_type_ref_scalar(scalar);
            return 1;
        }
        if (!check(parser, TOKEN_IDENT)){
            set_error_expected(parser, "type name");
            return 0;
        }
        {
            int nominal_id = -1;
            if (!parse_nominal_type_id(parser, &nominal_id))
                return 0;
            *out = noll_type_ref_nominal(nominal_id);
            return 1;
        }
    }
}
static Stmt *parse_function(Parser *parser){
    Token name = parser->current;
    if (!match(parser, TOKEN_IDENT) || !match(parser, TOKEN_LPAREN))
        return NULL;
    char **parameters = NULL;
    NollTypeRef *parameter_types = NULL;
    size_t count = 0;
    if (!check(parser, TOKEN_RPAREN)){
        while (1){
            if (!check(parser, TOKEN_IDENT))
                goto fail;
            Token token = parser->current;
            char *parameter = malloc(token.length + 1);
            if (!parameter)
                goto fail;
            memcpy(parameter, token.start, token.length);
            parameter[token.length] = '\0';
            for (size_t i = 0; i < count; i++){
                if (strcmp(parameters[i], parameter) == 0){
                    free(parameter);
                    goto fail;
                }
            }
            if (count >= SIZE_MAX / sizeof(*parameters)){
                free(parameter);
                goto fail;
            }
            char **items = realloc(parameters, (count + 1) * sizeof(*parameters));
            if (!items){
                free(parameter);
                goto fail;
            }
            parameters = items;
            parameters[count] = parameter;
            count++;
            advance(parser);
            NollTypeRef parameter_type = noll_type_ref_scalar(NOLL_TYPE_INVALID);
            if (match(parser, TOKEN_COLON)){
                if (!parse_type_ref(parser, &parameter_type))
                    goto fail;
            }
            NollTypeRef *type_items = realloc(parameter_types, count * sizeof(*parameter_types));
            if (!type_items)
                goto fail;
            parameter_types = type_items;
            parameter_types[count - 1] = parameter_type;
            if (!match(parser, TOKEN_COMMA))
                break;
        }
    }
    if (!match(parser, TOKEN_RPAREN))
        goto fail;
    NollTypeRef return_type = noll_type_ref_scalar(NOLL_TYPE_INVALID);
    if (match(parser, TOKEN_ARROW)){
        if (!parse_type_ref(parser, &return_type))
            goto fail;
    }
    Stmt *body = NULL;
    if (match(parser, TOKEN_ASSIGN)){
        Expr *expression = parser_parse_expression(parser);
        if (!expression)
            goto fail;
        body = stmt_expression(expression);
        if (!body){
            expr_free(expression);
            goto fail;
        }
    } else if (check(parser, TOKEN_LBRACE)){
        body = parse_block(parser);
        if (!body)
            goto fail;
    } else {
        goto fail;
    }
    Stmt *stmt = located_stmt(stmt_function(name.start, name.length, parameters, count, body), name);
    if (!stmt){
        stmt_free(body);
        goto fail;
    }
    stmt->as.function.parameter_types = parameter_types;
    parameter_types = NULL;
    stmt->as.function.return_type = return_type;
    match(parser, TOKEN_SEMICOLON);
    return stmt;
fail:
    set_error(parser, "malformed function declaration");
    free(parameter_types);
    free_parameters(parameters, count);
    return NULL;
}

static Stmt *parse_extern(Parser *parser){
    /* extern already consumed; next must be "C", then fn declaration
     * with typed parameters, a typed return, and no body. */
    if (!check(parser, TOKEN_STRING)){
        set_error_expected(parser, "string literal \"C\"");
        return NULL;
    }
    Token linkage = parser->current;
    if (!(linkage.length == 3 && memcmp(linkage.start, "\"C\"", 3) == 0)){
        set_error_expected(parser, "\"C\" linkage");
        return NULL;
    }
    advance(parser);
    if (!match(parser, TOKEN_FN)){
        set_error_expected(parser, "'fn'");
        return NULL;
    }
    Token name = parser->current;
    if (!match(parser, TOKEN_IDENT) || !match(parser, TOKEN_LPAREN)){
        set_error_expected(parser, "identifier and '('");
        return NULL;
    }
    char **parameters = NULL;
    NollTypeRef *parameter_types = NULL;
    size_t count = 0;
    if (!check(parser, TOKEN_RPAREN)){
        while (1){
            if (!check(parser, TOKEN_IDENT))
                goto fail;
            Token token = parser->current;
            char *parameter = malloc(token.length + 1);
            if (!parameter)
                goto fail;
            memcpy(parameter, token.start, token.length);
            parameter[token.length] = '\0';
            for (size_t i = 0; i < count; i++){
                if (strcmp(parameters[i], parameter) == 0){
                    free(parameter);
                    goto fail;
                }
            }
            if (count >= SIZE_MAX / sizeof(*parameters)){
                free(parameter);
                goto fail;
            }
            char **items = realloc(parameters, (count + 1) * sizeof(*parameters));
            if (!items){
                free(parameter);
                goto fail;
            }
            parameters = items;
            parameters[count] = parameter;
            count++;
            advance(parser);
            NollTypeRef parameter_type = noll_type_ref_scalar(NOLL_TYPE_INVALID);
            if (match(parser, TOKEN_COLON)){
                if (!parse_type_ref(parser, &parameter_type))
                    goto fail;
            }
            NollTypeRef *type_items = realloc(parameter_types, count * sizeof(*parameter_types));
            if (!type_items)
                goto fail;
            parameter_types = type_items;
            parameter_types[count - 1] = parameter_type;
            if (!match(parser, TOKEN_COMMA))
                break;
        }
    }
    if (!match(parser, TOKEN_RPAREN))
        goto fail;
    NollTypeRef return_type = noll_type_ref_scalar(NOLL_TYPE_INVALID);
    if (match(parser, TOKEN_ARROW)){
        if (!parse_type_ref(parser, &return_type))
            goto fail;
    }
    {
        Stmt *stmt = located_stmt(stmt_extern_decl(name.start, name.length, parameters, count, parameter_types, return_type), name);
        if (!stmt)
            goto fail;
        match(parser, TOKEN_SEMICOLON);
        return stmt;
    }
fail:
    set_error(parser, "malformed extern declaration");
    free(parameter_types);
    free_parameters(parameters, count);
    return NULL;
}
static Stmt *parse_aggregate_decl(Parser *parser, int is_union, int is_enum){
    Token name = parser->current;
    if (!match(parser, TOKEN_IDENT)){
        set_error_expected(parser, "identifier");
        return NULL;
    }
    NollType underlying = NOLL_TYPE_INVALID;
    if (is_enum && match(parser, TOKEN_COLON)){
        if (!parse_scalar_type_name(parser, &underlying))
            return NULL;
    }
    if (is_enum && underlying == NOLL_TYPE_INVALID)
        underlying = NOLL_TYPE_I32;
    if (!match(parser, TOKEN_LBRACE)){
        set_error_expected(parser, "'{'");
        return NULL;
    }
    NollField *fields = NULL;
    size_t count = 0;
    int64_t next_discriminant = 0;
    while (!check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_EOF)){
        if (!check(parser, TOKEN_IDENT)){
            set_error_expected(parser, "field name");
            goto agg_fail;
        }
        Token field_token = parser->current;
        advance(parser);
        NollField field;
        memset(&field, 0, sizeof(field));
        field.name = malloc(field_token.length + 1);
        if (!field.name)
            goto agg_fail;
        memcpy(field.name, field_token.start, field_token.length);
        field.name[field_token.length] = '\0';
        field.type = noll_type_ref_scalar(NOLL_TYPE_INVALID);
        field.discriminant = next_discriminant;
        if (is_enum && check(parser, TOKEN_LPAREN)){
            advance(parser);
            if (!check(parser, TOKEN_RPAREN)){
                while (1){
                    NollTypeRef payload = noll_type_ref_scalar(NOLL_TYPE_INVALID);
                    if (!parse_type_ref(parser, &payload)){
                        free(field.name);
                        goto agg_fail;
                    }
                    NollTypeRef *items = realloc(field.payload_types, (field.payload_count + 1) * sizeof(*items));
                    if (!items){
                        free(field.name);
                        goto agg_fail;
                    }
                    field.payload_types = items;
                    field.payload_types[field.payload_count++] = payload;
                    if (!match(parser, TOKEN_COMMA))
                        break;
                }
            }
            if (!match(parser, TOKEN_RPAREN)){
                free(field.name);
                goto agg_fail;
            }
        }
        if (is_enum){
            if (match(parser, TOKEN_ASSIGN)){
                int negative = match(parser, TOKEN_MINUS);
                if (!check(parser, TOKEN_NUMBER)){
                    free(field.name);
                    set_error_expected(parser, "integer discriminant");
                    goto agg_fail;
                }
                Token number = parser->current;
                uint64_t magnitude = 0;
                int overflow = 0;
                for (size_t i = 0; i < number.length; i++){
                    char ch = number.start[i];
                    if (ch < '0' || ch > '9'){ overflow = 1; break; }
                    unsigned digit = (unsigned)(ch - '0');
                    if (magnitude > (UINT64_MAX - digit) / 10)
                        overflow = 1;
                    else
                        magnitude = magnitude * 10 + digit;
                }
                if (overflow){
                    free(field.name);
                    set_error_expected(parser, "integer discriminant");
                    goto agg_fail;
                }
                advance(parser);
                field.discriminant = negative ? -(int64_t)magnitude : (int64_t)magnitude;
            }
            next_discriminant = field.discriminant + 1;
        } else {
            if (!match(parser, TOKEN_COLON)){
                free(field.name);
                set_error_expected(parser, "':'");
                goto agg_fail;
            }
            if (!parse_type_ref(parser, &field.type)){
                free(field.name);
                goto agg_fail;
            }
        }
        if (count >= SIZE_MAX / sizeof(*fields)){
            free(field.name);
            goto agg_fail;
        }
        NollField *items = realloc(fields, (count + 1) * sizeof(*fields));
        if (!items){
            free(field.name);
            goto agg_fail;
        }
        fields = items;
        fields[count++] = field;
        if (!match(parser, TOKEN_COMMA))
            break;
        if (check(parser, TOKEN_RBRACE))
            break;
    }
    if (!match(parser, TOKEN_RBRACE)){
        set_error_expected(parser, "'}'");
        goto agg_fail;
    }
    {
        int nominal_id = parser_resolve_nominal(parser, name.start, name.length, 1);
        if (nominal_id < 0)
            goto agg_fail;
        if (!noll_types_define(nominal_id, is_union, is_enum, underlying, fields, count))
            goto agg_fail;
        fields = NULL;
        Stmt *stmt = located_stmt(stmt_aggregate_decl(name.start, name.length, nominal_id, is_union, is_enum, underlying), name);
        if (!stmt)
            goto agg_fail_no_fields;
        match(parser, TOKEN_SEMICOLON);
        return stmt;
    }
agg_fail_no_fields:
    free(fields);
    return NULL;
agg_fail:
    set_error(parser, "malformed aggregate declaration");
    for (size_t i = 0; i < count; i++){
        free(fields[i].name);
        free(fields[i].payload_types);
    }
    free(fields);
    return NULL;
}
static int keep_imports_next;
int parser_parse_statement_into_keep_imports(Parser *parser, Stmt ***items, size_t *count){
    keep_imports_next = 1;
    int rc = parser_parse_statement_into(parser, items, count);
    keep_imports_next = 0;
    return rc;
}
int parser_parse_statement_into(Parser *parser, Stmt ***items, size_t *count){
    if (!parser || !items || !count)
        return -1;
    if (parser->current.kind == TOKEN_EOF)
        return 0;
    Stmt *stmt = parser_parse_statement(parser);
    if (!stmt)
        return -1;
    if (stmt->is_import && stmt->kind == STMT_BLOCK && !keep_imports_next){
        Stmt **children = stmt->as.block.statements;
        size_t child_count = stmt->as.block.statement_count;
        stmt->as.block.statements = NULL;
        stmt->as.block.statement_count = 0;
        stmt_free(stmt);
        for (size_t i = 0; i < child_count; i++){
            Stmt **grown = realloc(*items, (*count + 1) * sizeof(**items));
            if (!grown){
                for (size_t j = i; j < child_count; j++)
                    stmt_free(children[j]);
                free(children);
                return -1;
            }
            *items = grown;
            (*items)[(*count)++] = children[i];
        }
        free(children);
        return 1;
    }
    Stmt **grown = realloc(*items, (*count + 1) * sizeof(**items));
    if (!grown){
        stmt_free(stmt);
        return -1;
    }
    *items = grown;
    (*items)[(*count)++] = stmt;
    return 1;
}

/* Block statement: { statement* } */
static Stmt *parse_block(Parser *parser){
    Token token = parser->current;
    if (!match(parser, TOKEN_LBRACE))
        return NULL;
    Stmt **statements = NULL;
    size_t count = 0;
    while (!check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_EOF)){
        if (parser_parse_statement_into(parser, &statements, &count) < 0)
            goto fail;
    }
    if (!match(parser, TOKEN_RBRACE)){
        set_error_expected(parser, "'}'");
        goto fail;
    }
    Stmt *stmt = located_stmt(stmt_block(statements, count), token);
    if (!stmt)
        goto fail;
    match(parser, TOKEN_SEMICOLON);
    return stmt;
fail:
    for (size_t i = 0; i < count; i++)
        stmt_free(statements[i]);
    free(statements);
    return NULL;
}

/* If statement: if (expression) block [else (block | if)]; TOKEN_IF already consumed */
static Stmt *parse_if(Parser *parser, Token token){
    int parenthesized = match(parser, TOKEN_LPAREN);
    Expr *condition = parser_parse_expression(parser);
    if (!condition)
        return NULL;
    if (parenthesized && !match(parser, TOKEN_RPAREN)){
        set_error_expected(parser, "')'");
        expr_free(condition);
        return NULL;
    }
    if (!check(parser, TOKEN_LBRACE)){
        set_error_expected(parser, "'{'");
        expr_free(condition);
        return NULL;
    }
    Stmt *then_branch = parse_block(parser);
    if (!then_branch){
        expr_free(condition);
        return NULL;
    }
    Stmt *else_branch = NULL;
    if (match(parser, TOKEN_ELSE)){
        Token else_token = parser->current;
        if (match(parser, TOKEN_IF))
            else_branch = parse_if(parser, else_token);
        else if (check(parser, TOKEN_LBRACE))
            else_branch = parse_block(parser);
        if (!else_branch){
            expr_free(condition);
            stmt_free(then_branch);
            return NULL;
        }
    }
    Stmt *stmt = located_stmt(stmt_if(condition, then_branch, else_branch), token);
    if (!stmt){
        expr_free(condition);
        stmt_free(then_branch);
        stmt_free(else_branch);
        return NULL;
    }
    match(parser, TOKEN_SEMICOLON);
    return stmt;
}

/* While statement: while (expression) block; TOKEN_WHILE already consumed */
static Stmt *parse_while(Parser *parser, Token token){
    int parenthesized = match(parser, TOKEN_LPAREN);
    Expr *condition = parser_parse_expression(parser);
    if (!condition)
        return NULL;
    if (parenthesized && !match(parser, TOKEN_RPAREN)){
        set_error_expected(parser, "')'");
        expr_free(condition);
        return NULL;
    }
    if (!check(parser, TOKEN_LBRACE)){
        set_error_expected(parser, "'{'");
        expr_free(condition);
        return NULL;
    }
    Stmt *body = parse_block(parser);
    if (!body){
        expr_free(condition);
        return NULL;
    }
    Stmt *stmt = located_stmt(stmt_while(condition, body), token);
    if (!stmt){
        expr_free(condition);
        stmt_free(body);
        return NULL;
    }
    match(parser, TOKEN_SEMICOLON);
    return stmt;
}

static int for_clause_kind_ok(const Stmt *stmt){
    return !stmt || stmt->kind == STMT_LET || stmt->kind == STMT_EXPRESSION ||
           stmt->kind == STMT_ASSIGN || stmt->kind == STMT_ASSIGN_INDEX ||
           stmt->kind == STMT_ASSIGN_DEREF || stmt->kind == STMT_ASSIGN_FIELD;
}
/* For statement: for (init; cond; step) block. The init is a let,
 * assignment, or expression statement (its own semicolon is the
 * separator) or empty; an empty condition means true; the step
 * is an assignment/expression statement or empty. */
static char *copy_range(Parser *parser, const char *start, size_t length){
    (void)parser;
    char *copy = malloc(length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, start, length);
    copy[length] = '\0';
    return copy;
}
/* Namespace prefixing for aliased imports: top-level function
 * and aggregate names in the imported file gain an "alias."
 * prefix so they cannot collide with the importer's names.
 * Internal references inside the imported file are rewritten
 * only for declaration-adjacent uses resolved by name at parse
 * time (function calls are resolved at lowering by name, so
 * prefixing declaration names alone is not enough: see
 * prefix_import_names below). */
static int name_in_list(const char *name, char **list, size_t count){
    if (!name)
        return 0;
    for (size_t i = 0; i < count; i++){
        if (list[i] && strcmp(list[i], name) == 0)
            return 1;
    }
    return 0;
}
static char *make_prefixed_name(const char *alias, const char *name){
    size_t alen = strlen(alias);
    size_t nlen = strlen(name);
    char *out = malloc(alen + 1 + nlen + 1);
    if (!out)
        return NULL;
    memcpy(out, alias, alen);
    out[alen] = '.';
    memcpy(out + alen + 1, name, nlen + 1);
    return out;
}
static void rewrite_module_expr(Expr *expr, const char *alias, char **mod_names, size_t mod_count, char **locals, size_t local_count){
    if (!expr)
        return;
    switch (expr->kind){
    case EXPR_NUMBER:
    case EXPR_BOOL:
    case EXPR_NULL:
    case EXPR_SIZEOF:
    case EXPR_CHAR:
    case EXPR_STRING:
        break;
    case EXPR_SYMBOL:
        if (expr->as.symbol.name && !strchr(expr->as.symbol.name, '.') &&
            !name_in_list(expr->as.symbol.name, locals, local_count) &&
            name_in_list(expr->as.symbol.name, mod_names, mod_count)){
            char *r = make_prefixed_name(alias, expr->as.symbol.name);
            if (r){
                free(expr->as.symbol.name);
                expr->as.symbol.name = r;
            }
        }
        break;
    case EXPR_UNARY:
        rewrite_module_expr(expr->as.unary.operand, alias, mod_names, mod_count, locals, local_count);
        break;
    case EXPR_BINARY:
        rewrite_module_expr(expr->as.binary.left, alias, mod_names, mod_count, locals, local_count);
        rewrite_module_expr(expr->as.binary.right, alias, mod_names, mod_count, locals, local_count);
        break;
    case EXPR_INDEX:
        rewrite_module_expr(expr->as.index.base, alias, mod_names, mod_count, locals, local_count);
        rewrite_module_expr(expr->as.index.index, alias, mod_names, mod_count, locals, local_count);
        break;
    case EXPR_FIELD:
        rewrite_module_expr(expr->as.field.base, alias, mod_names, mod_count, locals, local_count);
        break;
    case EXPR_STRUCT_INIT:
        for (size_t i = 0; i < expr->as.struct_init.field_count; i++)
            rewrite_module_expr(expr->as.struct_init.values[i], alias, mod_names, mod_count, locals, local_count);
        break;
    case EXPR_ARRAY_INIT:
        for (size_t i = 0; i < expr->as.array_init.element_count; i++)
            rewrite_module_expr(expr->as.array_init.elements[i], alias, mod_names, mod_count, locals, local_count);
        break;
    case EXPR_VARIANT_CTOR:
        for (size_t i = 0; i < expr->as.variant_ctor.argument_count; i++)
            rewrite_module_expr(expr->as.variant_ctor.arguments[i], alias, mod_names, mod_count, locals, local_count);
        break;
    case EXPR_TRY:
        rewrite_module_expr(expr->as.try_expr.operand, alias, mod_names, mod_count, locals, local_count);
        break;
    case EXPR_MATCH:
        rewrite_module_expr(expr->as.match.scrutinee, alias, mod_names, mod_count, locals, local_count);
        for (size_t i = 0; i < expr->as.match.arm_count; i++){
            MatchArm *arm = &expr->as.match.arms[i];
            size_t added = arm->binding_count;
            char **next_locals = locals;
            if (added > 0){
                next_locals = malloc((local_count + added) * sizeof(char *));
                if (next_locals){
                    if (local_count)
                        memcpy(next_locals, locals, local_count * sizeof(char *));
                    for (size_t b = 0; b < added; b++)
                        next_locals[local_count + b] = arm->bindings[b];
                } else {
                    next_locals = locals;
                    added = 0;
                }
            }
            rewrite_module_expr(arm->result, alias, mod_names, mod_count, next_locals, local_count + added);
            if (next_locals != locals)
                free(next_locals);
        }
        break;
    case EXPR_CALL:
        if (expr->as.call.name && !strchr(expr->as.call.name, '.') &&
            !name_in_list(expr->as.call.name, locals, local_count) &&
            name_in_list(expr->as.call.name, mod_names, mod_count)){
            char *r = make_prefixed_name(alias, expr->as.call.name);
            if (r){
                free(expr->as.call.name);
                expr->as.call.name = r;
            }
        }
        for (size_t i = 0; i < expr->as.call.argument_count; i++)
            rewrite_module_expr(expr->as.call.arguments[i], alias, mod_names, mod_count, locals, local_count);
        break;
    }
}
static void rewrite_module_stmt(Stmt *stmt, const char *alias, char **mod_names, size_t mod_count, char ***locals, size_t *local_count){
    if (!stmt)
        return;
    switch (stmt->kind){
    case STMT_EXPRESSION:
        rewrite_module_expr(stmt->as.expression, alias, mod_names, mod_count, *locals, *local_count);
        break;
    case STMT_LET:
        rewrite_module_expr(stmt->as.let.initializer, alias, mod_names, mod_count, *locals, *local_count);
        if (stmt->as.let.name){
            char **grown = realloc(*locals, (*local_count + 1) * sizeof(char *));
            if (grown){
                *locals = grown;
                (*locals)[(*local_count)++] = stmt->as.let.name;
            }
        }
        break;
    case STMT_ASSIGN:
        rewrite_module_expr(stmt->as.assign.value, alias, mod_names, mod_count, *locals, *local_count);
        if (stmt->as.assign.name && !strchr(stmt->as.assign.name, '.') &&
            !name_in_list(stmt->as.assign.name, *locals, *local_count) &&
            name_in_list(stmt->as.assign.name, mod_names, mod_count)){
            char *r = make_prefixed_name(alias, stmt->as.assign.name);
            if (r){
                free(stmt->as.assign.name);
                stmt->as.assign.name = r;
            }
        }
        break;
    case STMT_ASSIGN_DEREF:
        rewrite_module_expr(stmt->as.assign_deref.pointer, alias, mod_names, mod_count, *locals, *local_count);
        rewrite_module_expr(stmt->as.assign_deref.value, alias, mod_names, mod_count, *locals, *local_count);
        break;
    case STMT_ASSIGN_INDEX:
        rewrite_module_expr(stmt->as.assign_index.base, alias, mod_names, mod_count, *locals, *local_count);
        rewrite_module_expr(stmt->as.assign_index.index, alias, mod_names, mod_count, *locals, *local_count);
        rewrite_module_expr(stmt->as.assign_index.value, alias, mod_names, mod_count, *locals, *local_count);
        break;
    case STMT_ASSIGN_FIELD:
        rewrite_module_expr(stmt->as.assign_field.base, alias, mod_names, mod_count, *locals, *local_count);
        rewrite_module_expr(stmt->as.assign_field.value, alias, mod_names, mod_count, *locals, *local_count);
        break;
    case STMT_RETURN:
        rewrite_module_expr(stmt->as.return_statement.value, alias, mod_names, mod_count, *locals, *local_count);
        break;
    case STMT_IF:
        rewrite_module_expr(stmt->as.if_statement.condition, alias, mod_names, mod_count, *locals, *local_count);
        rewrite_module_stmt(stmt->as.if_statement.then_branch, alias, mod_names, mod_count, locals, local_count);
        rewrite_module_stmt(stmt->as.if_statement.else_branch, alias, mod_names, mod_count, locals, local_count);
        break;
    case STMT_WHILE:
        rewrite_module_expr(stmt->as.while_statement.condition, alias, mod_names, mod_count, *locals, *local_count);
        rewrite_module_stmt(stmt->as.while_statement.body, alias, mod_names, mod_count, locals, local_count);
        break;
    case STMT_FOR: {
        size_t saved = *local_count;
        rewrite_module_stmt(stmt->as.for_statement.init, alias, mod_names, mod_count, locals, local_count);
        rewrite_module_expr(stmt->as.for_statement.condition, alias, mod_names, mod_count, *locals, *local_count);
        rewrite_module_stmt(stmt->as.for_statement.step, alias, mod_names, mod_count, locals, local_count);
        rewrite_module_stmt(stmt->as.for_statement.body, alias, mod_names, mod_count, locals, local_count);
        *local_count = saved;
        break;
    }
    case STMT_DEFER:
        rewrite_module_stmt(stmt->as.defer_stmt.stmt, alias, mod_names, mod_count, locals, local_count);
        break;
    case STMT_BLOCK: {
        size_t saved = *local_count;
        for (size_t i = 0; i < stmt->as.block.statement_count; i++)
            rewrite_module_stmt(stmt->as.block.statements[i], alias, mod_names, mod_count, locals, local_count);
        *local_count = saved;
        break;
    }
    case STMT_FUNCTION: {
        size_t saved = *local_count;
        for (size_t i = 0; i < stmt->as.function.parameter_count; i++){
            char **grown = realloc(*locals, (*local_count + 1) * sizeof(char *));
            if (grown){
                *locals = grown;
                (*locals)[(*local_count)++] = stmt->as.function.parameters[i];
            }
        }
        rewrite_module_stmt(stmt->as.function.body, alias, mod_names, mod_count, locals, local_count);
        *local_count = saved;
        break;
    }
    case STMT_EXTERN:
    case STMT_AGGREGATE:
    case STMT_BREAK:
    case STMT_CONTINUE:
        break;
    }
}
static void prefix_import_names(Stmt **items, size_t count, const char *alias){
    if (!alias || !alias[0])
        return;
    char **mod_names = malloc((count + 1) * sizeof(char *));
    size_t mod_count = 0;
    if (mod_names){
        for (size_t i = 0; i < count; i++){
            Stmt *stmt = items[i];
            if (!stmt)
                continue;
            const char *n = NULL;
            if (stmt->kind == STMT_FUNCTION || stmt->kind == STMT_EXTERN)
                n = stmt->as.function.name;
            else if (stmt->kind == STMT_LET)
                n = stmt->as.let.name;
            if (n && n[0] && !strchr(n, '.'))
                mod_names[mod_count++] = dup_range(n, strlen(n));
        }
    }
    size_t prefix_len = strlen(alias) + 1;
    for (size_t i = 0; i < count; i++){
        Stmt *stmt = items[i];
        if (!stmt)
            continue;
        char *old_name = NULL;
        if (stmt->kind == STMT_FUNCTION || stmt->kind == STMT_EXTERN)
            old_name = stmt->as.function.name;
        else if (stmt->kind == STMT_AGGREGATE)
            old_name = stmt->as.aggregate.name;
        else if (stmt->kind == STMT_LET)
            old_name = stmt->as.let.name;
        else
            continue;
        if (!old_name || !old_name[0])
            continue;
        if (strstr(old_name, "."))
            continue;
        size_t old_len = strlen(old_name);
        char *renamed = malloc(prefix_len + old_len + 1);
        if (!renamed)
            continue;
        memcpy(renamed, alias, prefix_len - 1);
        renamed[prefix_len - 1] = '.';
        memcpy(renamed + prefix_len, old_name, old_len + 1);
        free(old_name);
        if (stmt->kind == STMT_FUNCTION || stmt->kind == STMT_EXTERN)
            stmt->as.function.name = renamed;
        else if (stmt->kind == STMT_AGGREGATE)
            stmt->as.aggregate.name = renamed;
        else if (stmt->kind == STMT_LET)
            stmt->as.let.name = renamed;
    }
    if (mod_names && mod_count > 0){
        char **locals = NULL;
        size_t local_count = 0;
        for (size_t i = 0; i < count; i++){
            if (items[i] && items[i]->kind == STMT_LET)
                rewrite_module_expr(items[i]->as.let.initializer, alias, mod_names, mod_count, locals, local_count);
            else
                rewrite_module_stmt(items[i], alias, mod_names, mod_count, &locals, &local_count);
        }
        free(locals);
    }
    if (mod_names){
        for (size_t i = 0; i < mod_count; i++)
            free(mod_names[i]);
        free(mod_names);
    }
}
static int next_module_id = 1;
static void stamp_stmt_module_id(Stmt *stmt, int mod_id){
    if (!stmt)
        return;
    if (stmt->module_id == 0)
        stmt->module_id = mod_id;
    switch (stmt->kind){
    case STMT_BLOCK:
        for (size_t i = 0; i < stmt->as.block.statement_count; i++)
            stamp_stmt_module_id(stmt->as.block.statements[i], mod_id);
        break;
    case STMT_FUNCTION:
        stamp_stmt_module_id(stmt->as.function.body, mod_id);
        break;
    case STMT_IF:
        stamp_stmt_module_id(stmt->as.if_statement.then_branch, mod_id);
        stamp_stmt_module_id(stmt->as.if_statement.else_branch, mod_id);
        break;
    case STMT_WHILE:
        stamp_stmt_module_id(stmt->as.while_statement.body, mod_id);
        break;
    case STMT_FOR:
        stamp_stmt_module_id(stmt->as.for_statement.init, mod_id);
        stamp_stmt_module_id(stmt->as.for_statement.step, mod_id);
        stamp_stmt_module_id(stmt->as.for_statement.body, mod_id);
        break;
    case STMT_DEFER:
        stamp_stmt_module_id(stmt->as.defer_stmt.stmt, mod_id);
        break;
    default:
        break;
    }
}
static void stamp_module_visibility(Stmt **items, size_t count){
    int mod_id = next_module_id++;
    int has_pub = 0;
    for (size_t i = 0; i < count; i++){
        if (items[i] && items[i]->is_pub){
            has_pub = 1;
            break;
        }
    }
    for (size_t i = 0; i < count; i++){
        Stmt *s = items[i];
        if (!s)
            continue;
        int own = (s->module_id == 0);
        stamp_stmt_module_id(s, mod_id);
        if (own && has_pub && !s->is_pub &&
            (s->kind == STMT_FUNCTION || s->kind == STMT_EXTERN ||
             s->kind == STMT_AGGREGATE || s->kind == STMT_LET)){
            s->is_private = 1;
        }
    }
}
/* Range form: for name in lo..hi { body } desugars to a C-style
 * for over a fresh i64 variable (hi itself evaluated once into a
 * hidden bound, exclusive; hi + bare ..= is inclusive). Bounds
 * must be integer-valued; the checker enforces the types. */
/* Iterator form: for x in coll { body } desugars to an
 * index-cursor while loop using the collection's <type>_next /
 * <type>_next_done convention is NOT assumed; instead this form
 * is only for range expressions and i64 collections handled by
 * parse_for_range. For general collections the parser emits a
 * while over an index variable named __noll_iter_idx and calls
 * no helpers: body must use the collection directly. To keep
 * semantics honest, this function is intentionally not wired
 * as a separate syntactic form; for-in over ranges is handled
 * by parse_for_range, and collection iteration uses explicit
 * cursor helpers from stdlib (ivec_next, utf8_next). */
static Stmt *parse_for_range(Parser *parser, Token token, Token name_token, int inclusive){
    /* lo is a primary/postfix expression only: a full binary
     * parse would swallow the range operator. Parse a unary
     * expression, then require DOTDOT (or DOT DOT) before hi. */
    Expr *lo = parse_unary(parser);
    (void)inclusive;
    if (parser->current.kind == TOKEN_DOTDOT){
        inclusive = 0;
        advance(parser);
        if (parser->current.kind == TOKEN_ASSIGN){
            inclusive = 1;
            advance(parser);
        }
    } else if (parser->current.kind == TOKEN_DOTDOTEQ){
        inclusive = 1;
        advance(parser);
    } else if (parser->current.kind == TOKEN_DOT){
        advance(parser);
        if (parser->current.kind != TOKEN_DOT){
            set_error_expected(parser, "'..'");
            expr_free(lo);
            return NULL;
        }
        advance(parser);
    } else {
        set_error_expected(parser, "'..'");
        expr_free(lo);
        return NULL;
    }
    if (!lo)
        return NULL;
    Expr *hi = parser_parse_expression(parser);
    if (!hi){
        expr_free(lo);
        return NULL;
    }
    if (!check(parser, TOKEN_LBRACE)){
        set_error_expected(parser, "'{'");
        expr_free(lo);
        expr_free(hi);
        return NULL;
    }
    Stmt *body = parse_block(parser);
    if (!body){
        expr_free(lo);
        expr_free(hi);
        return NULL;
    }
    char *name = copy_range(parser, name_token.start, name_token.length);
    char *bound_name = copy_range(parser, "__noll_range_hi", 14);
    if (!name || !bound_name){
        free(name);
        free(bound_name);
        expr_free(lo);
        expr_free(hi);
        stmt_free(body);
        return NULL;
    }
    Stmt *init_let = stmt_let(name, strlen(name), lo);
    Stmt *bound_let = stmt_let(bound_name, strlen(bound_name), hi);
    if (init_let)
        init_let->as.let.type = noll_type_ref_scalar(NOLL_TYPE_I64);
    if (bound_let)
        bound_let->as.let.type = noll_type_ref_scalar(NOLL_TYPE_I64);
    Expr *condition = NULL;
    Expr *step_expr = NULL;
    Stmt *step = NULL;
    Stmt *stmt = NULL;
    if (!init_let || !bound_let)
        goto range_fail;
    {
        Expr *var_ref = expr_symbol(name, strlen(name));
        Expr *bound_ref = expr_symbol(bound_name, strlen(bound_name));
        if (!var_ref || !bound_ref){
            expr_free(var_ref);
            expr_free(bound_ref);
            goto range_fail;
        }
        condition = expr_binary(inclusive ? BINARY_LE : BINARY_LT, var_ref, bound_ref);
        if (!condition)
            goto range_fail;
    }
    {
        Expr *var_ref = expr_symbol(name, strlen(name));
        Expr *one = expr_number("1", 1);
        if (!var_ref || !one){
            expr_free(var_ref);
            expr_free(one);
            goto range_fail;
        }
        step_expr = expr_binary(BINARY_ADD, var_ref, one);
        if (!step_expr)
            goto range_fail;
        step = stmt_assign(name, strlen(name), step_expr);
        if (!step)
            goto range_fail;
        step_expr = NULL;
    }
    {
        Stmt **stmts = malloc(2 * sizeof(*stmts));
        if (!stmts)
            goto range_fail;
        stmts[0] = bound_let;
        stmts[1] = stmt_for(init_let, condition, step, body);
        if (!stmts[1]){
            free(stmts);
            goto range_fail;
        }
        bound_let = NULL;
        init_let = NULL;
        condition = NULL;
        step = NULL;
        body = NULL;
        stmt = located_stmt(stmt_block(stmts, 2), token);
        if (!stmt){
            stmt_free(stmts[0]);
            stmt_free(stmts[1]);
            free(stmts);
            return NULL;
        }
    }
    free(name);
    free(bound_name);
    match(parser, TOKEN_SEMICOLON);
    return stmt;
range_fail:
    free(name);
    free(bound_name);
    stmt_free(init_let);
    stmt_free(bound_let);
    expr_free(condition);
    expr_free(step_expr);
    stmt_free(step);
    expr_free(lo);
    expr_free(hi);
    stmt_free(body);
    return NULL;
}
static Stmt *parse_for(Parser *parser, Token token){
    Stmt *init = NULL;
    Expr *condition = NULL;
    Stmt *step = NULL;
    Stmt *body = NULL;
    if (parser->current.kind == TOKEN_IDENT){
        Token name_token = parser->current;
        advance(parser);
        if (parser->current.kind == TOKEN_IDENT && parser->current.length == 2 &&
            parser->current.start[0] == 'i' && parser->current.start[1] == 'n'){
            advance(parser);
            return parse_for_range(parser, token, name_token, 0);
        }
        set_error_expected(parser, "'('");
        return NULL;
    }
    if (!match(parser, TOKEN_LPAREN)){
        set_error_expected(parser, "'('");
        return NULL;
    }
    /* Range form detection: IDENT 'in' ..  ('in' is a plain
     * identifier in this lexer, matched by text). */
    if (parser->current.kind == TOKEN_IDENT){
        Token saved = parser->current;
        advance(parser);
        int is_range_kw = saved.length == 2 && saved.start[0] == 'i' && saved.start[1] == 'n';
        if (is_range_kw && parser->current.kind == TOKEN_IDENT){
            return parse_for_range(parser, token, saved, 0);
        }
        /* Not a range: rewind by re-lexing is not available, so
         * treat the identifier as the start of the classic init
         * statement via the normal statement parser path is not
         * possible here; fall through by parsing assignment to
         * this name is handled below through saved. */
        if (is_range_kw){
            set_error_expected(parser, "range variable");
            return NULL;
        }
        if (parser->current.kind == TOKEN_ASSIGN){
            advance(parser);
            Expr *value = parser_parse_expression(parser);
            if (!value)
                return NULL;
            if (!match(parser, TOKEN_SEMICOLON)){
                set_error_expected(parser, "';'");
                expr_free(value);
                return NULL;
            }
            init = stmt_assign(saved.start, saved.length, value);
            if (!init){
                expr_free(value);
                return NULL;
            }
        } else if (parser->current.kind == TOKEN_SEMICOLON){
            advance(parser);
            Expr *value = expr_symbol(saved.start, saved.length);
            init = located_stmt(stmt_expression(value), saved);
            if (!init){
                expr_free(value);
                return NULL;
            }
        } else {
            set_error_expected(parser, "for initializer");
            return NULL;
        }
        goto classic_condition;
    }
    if (match(parser, TOKEN_SEMICOLON)){
        init = NULL;
    } else {
        init = parser_parse_statement(parser);
        if (!init)
            return NULL;
        if (!for_clause_kind_ok(init)){
            set_error_expected(parser, "for initializer");
            goto fail;
        }
    }
classic_condition:
    if (match(parser, TOKEN_SEMICOLON)){
        condition = NULL;
    } else {
        condition = parser_parse_expression(parser);
        if (!condition)
            goto fail;
        if (!match(parser, TOKEN_SEMICOLON)){
            set_error_expected(parser, "';'");
            goto fail;
        }
    }
    if (check(parser, TOKEN_RPAREN)){
        step = NULL;
    } else {
        step = parser_parse_statement(parser);
        if (!step)
            goto fail;
        if (!for_clause_kind_ok(step)){
            set_error_expected(parser, "for step");
            goto fail;
        }
    }
    if (!match(parser, TOKEN_RPAREN)){
        set_error_expected(parser, "')'");
        goto fail;
    }
    if (!check(parser, TOKEN_LBRACE)){
        set_error_expected(parser, "'{'");
        goto fail;
    }
    body = parse_block(parser);
    if (!body)
        goto fail;
    {
        Stmt *stmt = located_stmt(stmt_for(init, condition, step, body), token);
        if (!stmt)
            goto fail;
        match(parser, TOKEN_SEMICOLON);
        return stmt;
    }
fail:
    stmt_free(init);
    expr_free(condition);
    stmt_free(step);
    stmt_free(body);
    return NULL;
}

/* Return statement: return [expression]; TOKEN_RETURN already consumed */
static Stmt *parse_return(Parser *parser, Token token){
    Expr *value = NULL;
    if (!check(parser, TOKEN_RBRACE) && !check(parser, TOKEN_SEMICOLON) && !check(parser, TOKEN_EOF)){
        value = parser_parse_expression(parser);
        if (!value)
            return NULL;
    }
    Stmt *stmt = located_stmt(stmt_return(value), token);
    if (!stmt){
        expr_free(value);
        return NULL;
    }
    match(parser, TOKEN_SEMICOLON);
    return stmt;
}

Stmt *parser_parse_statement(Parser *parser){
    if (check(parser, TOKEN_LBRACE))
        return parse_block(parser);
    if (check(parser, TOKEN_RETURN)){
        Token token = parser->current;
        advance(parser);
        return parse_return(parser, token);
    }
    if (check(parser, TOKEN_WHILE)){
        Token token = parser->current;
        advance(parser);
        return parse_while(parser, token);
    }
    if (check(parser, TOKEN_FOR)){
        Token token = parser->current;
        advance(parser);
        return parse_for(parser, token);
    }
    if (check(parser, TOKEN_BREAK)){
        Token token = parser->current;
        advance(parser);
        Stmt *stmt = located_stmt(stmt_break(), token);
        match(parser, TOKEN_SEMICOLON);
        return stmt;
    }
    if (check(parser, TOKEN_CONTINUE)){
        Token token = parser->current;
        advance(parser);
        Stmt *stmt = located_stmt(stmt_continue(), token);
        match(parser, TOKEN_SEMICOLON);
        return stmt;
    }
    if (check(parser, TOKEN_DEFER)){
        Token token = parser->current;
        advance(parser);
        Stmt *body = parser_parse_statement(parser);
        if (!body)
            return NULL;
        Stmt *stmt = located_stmt(stmt_defer(body), token);
        if (!stmt){
            stmt_free(body);
            return NULL;
        }
        return stmt;
    }
    if (check(parser, TOKEN_IF)){
        Token token = parser->current;
        advance(parser);
        return parse_if(parser, token);
    }
    if (match(parser, TOKEN_PUB)){
        Stmt *decl = NULL;
        if (match(parser, TOKEN_STRUCT))
            decl = parse_aggregate_decl(parser, 0, 0);
        else if (match(parser, TOKEN_UNION))
            decl = parse_aggregate_decl(parser, 1, 0);
        else if (match(parser, TOKEN_ENUM))
            decl = parse_aggregate_decl(parser, 0, 1);
        else if (match(parser, TOKEN_FN))
            decl = parse_function(parser);
        else if (match(parser, TOKEN_EXTERN))
            decl = parse_extern(parser);
        else if (match(parser, TOKEN_LET)){
            Token name = parser->current;
            if (!match(parser, TOKEN_IDENT)){
                set_error_expected(parser, "identifier");
                return NULL;
            }
            NollTypeRef let_type = noll_type_ref_scalar(NOLL_TYPE_INVALID);
            if (match(parser, TOKEN_COLON)){
                if (!parse_type_ref(parser, &let_type))
                    return NULL;
            }
            if (!match(parser, TOKEN_ASSIGN)){
                set_error_expected(parser, "'='");
                return NULL;
            }
            Expr *initializer = parser_parse_expression(parser);
            if (!initializer)
                return NULL;
            decl = located_stmt(stmt_let(name.start, name.length, initializer), name);
            if (decl)
                decl->as.let.type = let_type;
            else
                expr_free(initializer);
            match(parser, TOKEN_SEMICOLON);
        } else {
            set_error_expected(parser, "declaration after 'pub'");
            return NULL;
        }
        if (decl)
            decl->is_pub = 1;
        return decl;
    }
    if (match(parser, TOKEN_STRUCT))
        return parse_aggregate_decl(parser, 0, 0);
    if (match(parser, TOKEN_UNION))
        return parse_aggregate_decl(parser, 1, 0);
    if (match(parser, TOKEN_ENUM))
        return parse_aggregate_decl(parser, 0, 1);
    if (match(parser, TOKEN_EXTERN))
        return parse_extern(parser);
    if (match(parser, TOKEN_FN))
        return parse_function(parser);
    if (check(parser, TOKEN_IMPORT)){
        Token import_token = parser->current;
        advance(parser);
        if (!check(parser, TOKEN_STRING)){
            set_error_expected(parser, "string literal path");
            return NULL;
        }
        Token path_token = parser->current;
        advance(parser);
        /* Decode the path (same escape rules as string literals). */
        char *relative = NULL;
        {
            const char *text = path_token.start;
            size_t length = path_token.length;
            size_t inner = length >= 2 ? length - 2 : 0;
            relative = malloc(inner + 1);
            if (!relative)
                return NULL;
            size_t pos = 1;
            size_t out = 0;
            int ok = 1;
            while (pos < length - 1){
                if (text[pos] == '\\'){
                    pos++;
                    int byte = decode_escape_byte(text, length - 1, &pos);
                    if (byte < 0){ ok = 0; break; }
                    relative[out++] = (char)byte;
                } else {
                    relative[out++] = text[pos++];
                }
            }
            relative[out] = '\0';
            if (!ok){
                free(relative);
                set_error(parser, "invalid import path");
                return NULL;
            }
        }
        char *module_alias = NULL;
        if (parser->current.kind == TOKEN_IDENT && parser->current.length == 2 &&
            parser->current.start[0] == 'a' && parser->current.start[1] == 's'){
            advance(parser);
            Token alias_token = parser->current;
            if (!match(parser, TOKEN_IDENT)){
                set_error_expected(parser, "module alias");
                free(relative);
                return NULL;
            }
            module_alias = copy_range(parser, alias_token.start, alias_token.length);
            if (!module_alias){
                free(relative);
                return NULL;
            }
        }
        char *resolved = join_path(parser->base_dir, relative);
        if (!resolved){
            free(module_alias);
            free(relative);
            return NULL;
        }
        char *canonical = canonical_path(resolved);
        match(parser, TOKEN_SEMICOLON);
        if (!canonical){
            free(module_alias);
            free(resolved);
            free(relative);
            return NULL;
        }
        if (parser->imports && import_stack_contains(parser->imports, canonical)){
            free(module_alias);
            free(canonical);
            free(resolved);
            free(relative);
            set_error(parser, "import cycle");
            return NULL;
        }
        char *source = read_whole_file(resolved);
        if (!source && strcmp(resolved, relative) != 0){
            /* Fall back to the path as written (relative to the
             * working directory, e.g. std/ from the repo root). */
            free(canonical);
            free(resolved);
            resolved = dup_range(relative, strlen(relative));
            canonical = resolved ? canonical_path(resolved) : NULL;
            if (!resolved || !canonical){
                free(module_alias);
                free(resolved);
                free(canonical);
                free(relative);
                return NULL;
            }
            if (parser->imports && import_stack_contains(parser->imports, canonical)){
                free(canonical);
                free(resolved);
                free(relative);
                set_error(parser, "import cycle");
                return NULL;
            }
            source = read_whole_file(resolved);
            if (!source){
                /* Last resort: one directory above the working
                 * directory (running tests from a subdirectory). */
                char *parent_path = join_path("..", relative);
                if (parent_path){
                    free(canonical);
                    free(resolved);
                    resolved = parent_path;
                    canonical = canonical_path(resolved);
                    if (!canonical){
                        free(resolved);
                        free(relative);
                        return NULL;
                    }
                    if (parser->imports && import_stack_contains(parser->imports, canonical)){
                        free(canonical);
                        free(resolved);
                        free(relative);
                        set_error(parser, "import cycle");
                        return NULL;
                    }
                    source = read_whole_file(resolved);
                }
            }
        }
        if (!source){
            free(canonical);
            free(resolved);
            free(relative);
            set_error(parser, "cannot open imported file");
            return NULL;
        }
        if (parser->imports && !import_stack_push(parser->imports, canonical)){
            free(canonical);
            free(resolved);
            free(relative);
            free(source);
            return NULL;
        }
        Lexer child_lexer;
        Parser child;
        lexer_init(&child_lexer, source);
        memset(&child, 0, sizeof(child));
        child.lexer = &child_lexer;
        child.imports = parser->imports;
        child.module_prefix = module_alias;
        {
            const char *slash = strrchr(resolved, '/');
            child.base_dir = slash ? dup_range(resolved, (size_t)(slash - resolved)) : dup_range(".", 1);
        }
        advance(&child);
        Stmt **items = NULL;
        size_t count = 0;
        int failed = 0;
        while (child.current.kind != TOKEN_EOF){
            if (parser_parse_statement_into(&child, &items, &count) < 0){
                failed = 1;
                break;
            }
        }
        if (child.error_message && !failed)
            failed = 1;
        if (parser->imports)
            import_stack_pop(parser->imports);
        free(child.base_dir);
        /* relative is copied into the import block below before
         * this free would dangle; keep it alive until then. */
        free(source);
        free(canonical);
        free(resolved);
        if (failed){
            for (size_t i = 0; i < count; i++)
                stmt_free(items[i]);
            free(items);
            if (!parser->error_message)
                set_error(parser, child.error_message ? child.error_message : "import parse error");
            return NULL;
        }
        if (module_alias){
            prefix_import_names(items, count, module_alias);
            parser_add_module_alias(parser, module_alias);
        }
        stamp_module_visibility(items, count);
        Stmt *block = located_stmt(stmt_block(items, count), import_token);
        if (block){
            block->is_import = 1;
            block->import_alias = module_alias;
            module_alias = NULL;
            {
                size_t plen = strlen(relative);
                block->import_path = malloc(plen + 1);
                if (block->import_path)
                    memcpy(block->import_path, relative, plen + 1);
            }
        }
        free(relative);
        free(module_alias);
        if (!block){
            for (size_t i = 0; i < count; i++)
                stmt_free(items[i]);
            free(items);
            return NULL;
        }
        return block;
    }
    if (match(parser, TOKEN_LET)){
        Token name = parser->current;
        if (!match(parser, TOKEN_IDENT)){
            set_error_expected(parser, "identifier");
            return NULL;
        }
        NollTypeRef let_type = noll_type_ref_scalar(NOLL_TYPE_INVALID);
        if (match(parser, TOKEN_COLON)){
            if (!parse_type_ref(parser, &let_type))
                return NULL;
        }
        if (!match(parser, TOKEN_ASSIGN)){
            set_error_expected(parser, "'='");
            return NULL;
        }
        Expr *initializer = parser_parse_expression(parser);
        if (!initializer)
            return NULL;
        Stmt *stmt = located_stmt(stmt_let(name.start, name.length, initializer), name);
        if (stmt)
            stmt->as.let.type = let_type;
        if (!stmt)
            expr_free(initializer);
        match(parser, TOKEN_SEMICOLON);
        return stmt;
    }
    Expr *expr = parser_parse_expression(parser);
    if (!expr)
        return NULL;
    /* Assignment through a pointer or into an array element. */
    if ((expr->kind == EXPR_UNARY && expr->as.unary.op == UNARY_DEREF) && check(parser, TOKEN_ASSIGN)){
        advance(parser);
        Expr *value = parser_parse_expression(parser);
        if (!value){
            expr_free(expr);
            return NULL;
        }
        Stmt *assign = stmt_assign_deref(expr->as.unary.operand, value);
        if (assign){
            assign->line = expr->line;
            assign->column = expr->column;
            expr->as.unary.operand = NULL;
        }
        expr_free(expr);
        if (!assign){
            expr_free(value);
            return NULL;
        }
        match(parser, TOKEN_SEMICOLON);
        return assign;
    }
    if (expr->kind == EXPR_INDEX && check(parser, TOKEN_ASSIGN)){
        advance(parser);
        Expr *value = parser_parse_expression(parser);
        if (!value){
            expr_free(expr);
            return NULL;
        }
        Stmt *assign = stmt_assign_index(expr->as.index.base, expr->as.index.index, value);
        if (assign){
            assign->line = expr->line;
            assign->column = expr->column;
        }
        /* Re-home the base/index exprs into the statement. */
        Expr *moved_base = assign ? expr->as.index.base : NULL;
        Expr *moved_index = assign ? expr->as.index.index : NULL;
        (void)moved_base;
        (void)moved_index;
        if (!assign){
            expr_free(expr);
            expr_free(value);
            return NULL;
        }
        expr->as.index.base = NULL;
        expr->as.index.index = NULL;
        expr_free(expr);
        match(parser, TOKEN_SEMICOLON);
        return assign;
    }
    if (expr->kind == EXPR_FIELD && check(parser, TOKEN_ASSIGN)){
        advance(parser);
        Expr *value = parser_parse_expression(parser);
        if (!value){
            expr_free(expr);
            return NULL;
        }
        Stmt *assign = stmt_assign_field(expr->as.field.base, expr->as.field.field, strlen(expr->as.field.field), value);
        if (assign){
            assign->line = expr->line;
            assign->column = expr->column;
            expr->as.field.base = NULL;
            free(expr->as.field.field);
            expr->as.field.field = NULL;
        }
        expr_free(expr);
        if (!assign){
            expr_free(value);
            return NULL;
        }
        match(parser, TOKEN_SEMICOLON);
        return assign;
    }
    /* Assignment statement: a bare symbol followed by =. */
    if (expr->kind == EXPR_SYMBOL && check(parser, TOKEN_ASSIGN)){
        advance(parser);
        Expr *value = parser_parse_expression(parser);
        if (!value){
            expr_free(expr);
            return NULL;
        }
        Stmt *assign = stmt_assign(expr->as.symbol.name, strlen(expr->as.symbol.name), value);
        if (assign){
            assign->line = expr->line;
            assign->column = expr->column;
        }
        expr_free(expr);
        if (!assign){
            expr_free(value);
            return NULL;
        }
        match(parser, TOKEN_SEMICOLON);
        return assign;
    }
    Stmt *stmt = stmt_expression(expr);
    if (stmt){
        stmt->line = expr->line;
        stmt->column = expr->column;
    }
    if (!stmt)
        expr_free(expr);
    match(parser, TOKEN_SEMICOLON);
    return stmt;
}