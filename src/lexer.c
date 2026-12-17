/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <ctype.h>
#include <math.h>
#include <limits.h>
#include "tokenizer.h"


/* Basic character operations */
static bool is_at_end(Lexer *lexer){
    return lexer->source[lexer->cursor] == '\0';
}

static char peek(Lexer *lexer){
    return lexer->source[lexer->cursor];
}

static char peek_next(Lexer *lexer){
    if (is_at_end(lexer))
        return '\0';
    return lexer->source[lexer->cursor + 1];
}

static char advance(Lexer *lexer){
    char c = lexer->source[lexer->cursor++];
    if (c == '\n') {
        lexer->line++;
        lexer->column = 1;
    } else {
        lexer->column++;
    }
    return c;
}


/* Create a token from the current source position */
static Token make_token(
    Lexer *lexer,
    TokenKind kind,
    size_t start,
    size_t line,
    size_t column
) {
    Token token;
    token.kind = kind;
    token.start = lexer->source + start;
    token.length = lexer->cursor - start;
    token.line = line;
    token.column = column;
    return token;
}



/* Initialize lexer */
void lexer_init(Lexer *lexer, const char *source)
{
    lexer->source = source;
    lexer->cursor = 0;
    lexer->line = 1;
    lexer->column = 1;
}

/* Skip whitespace and single-line comments */
static void skip_trivia(Lexer *lexer)
{
    for (;;) {
        char c = peek(lexer);
        if (isspace((unsigned char)c)) {
            advance(lexer);
            continue;
        }
        if (c == '/' && peek_next(lexer) == '/') {
            while (!is_at_end(lexer) && peek(lexer) != '\n')
                advance(lexer);
            continue;
        }
        break;
    }
}


/* Identifier helpers */
static bool is_identifier_start(char c){
    return isalpha((unsigned char)c) || c == '_';
}

static bool is_identifier_continue(char c){
    return isalnum((unsigned char)c) || c == '_';
}

static TokenKind identifier_type(const char *start, size_t length){
    if (length == 6 && memcmp(start, "extern", 6) == 0)
        return TOKEN_EXTERN;
    if (length == 6 && memcmp(start, "struct", 6) == 0)
        return TOKEN_STRUCT;
    if (length == 5 && memcmp(start, "union", 5) == 0)
        return TOKEN_UNION;
    if (length == 4 && memcmp(start, "enum", 4) == 0)
        return TOKEN_ENUM;
    if (length == 2 && memcmp(start, "fn", 2) == 0)
        return TOKEN_FN;
    if (length == 3 && memcmp(start, "let", 3) == 0)
        return TOKEN_LET;
    if (length == 6 && memcmp(start, "return", 6) == 0)
        return TOKEN_RETURN;
    if (length == 2 && memcmp(start, "if", 2) == 0)
        return TOKEN_IF;
    if (length == 4 && memcmp(start, "else", 4) == 0)
        return TOKEN_ELSE;
    if (length == 5 && memcmp(start, "while", 5) == 0)
        return TOKEN_WHILE;
    if (length == 3 && memcmp(start, "for", 3) == 0)
        return TOKEN_FOR;
    if (length == 5 && memcmp(start, "break", 5) == 0)
        return TOKEN_BREAK;
    if (length == 8 && memcmp(start, "continue", 8) == 0)
        return TOKEN_CONTINUE;
    if (length == 4 && memcmp(start, "true", 4) == 0)
        return TOKEN_TRUE;
    if (length == 5 && memcmp(start, "false", 5) == 0)
        return TOKEN_FALSE;
    if (length == 4 && memcmp(start, "null", 4) == 0)
        return TOKEN_NULL;
    if (length == 5 && memcmp(start, "match", 5) == 0)
        return TOKEN_MATCH;
    if (length == 6 && memcmp(start, "import", 6) == 0)
        return TOKEN_IMPORT;
    if (length == 3 && memcmp(start, "pub", 3) == 0)
        return TOKEN_PUB;
    if (length == 5 && memcmp(start, "defer", 5) == 0)
        return TOKEN_DEFER;
    if (length == 5 && memcmp(start, "const", 5) == 0)
        return TOKEN_IDENT;
    return TOKEN_IDENT;
}

static Token scan_identifier(
    Lexer *lexer,
    size_t start,
    size_t line,
    size_t column
) {
    while (is_identifier_continue(peek(lexer)))
        advance(lexer);
    const char *text = lexer->source + start;
    size_t length = lexer->cursor - start;
    TokenKind kind = identifier_type(text, length);

    return make_token(lexer, kind, start, line, column);
}

/* Number scanner */
static Token scan_number(
    Lexer *lexer,
    size_t start,
    size_t line,
    size_t column
) {
    while (isdigit((unsigned char)peek(lexer)))
        advance(lexer);
    /* Range operator: digits followed by '..' (or '..=') ends
     * the number (peek_next is the char after the current one). */
    if (peek(lexer) == '.' && peek_next(lexer) == '.')
        return make_token(lexer, TOKEN_NUMBER, start, line, column);
    /* Decimal part */
    if (peek(lexer) == '.' &&
        isdigit((unsigned char)peek_next(lexer))) {
        advance(lexer);
        while (isdigit((unsigned char)peek(lexer)))
            advance(lexer);
    }

    /* Scientific notation: 1e-5, 2.5e+3 */
    if (peek(lexer) == 'e' || peek(lexer) == 'E') {
        const char *p = lexer->source + lexer->cursor + 1;
        if (*p == '+' || *p == '-')
            p++;
        if (isdigit((unsigned char)*p)) {
            advance(lexer);
            if (peek(lexer) == '+' || peek(lexer) == '-')
                advance(lexer);
            while (isdigit((unsigned char)peek(lexer)))
                advance(lexer);
        }
    }

    return make_token(
        lexer, TOKEN_NUMBER, start, line, column
    );
}

/* Match the next character */

static bool match(Lexer *lexer, char expected)
{
    if (is_at_end(lexer) || peek(lexer) != expected)
        return false;

    advance(lexer);
    return true;
}

/* Main scanner */

Token lexer_next_token(Lexer *lexer)
{
    skip_trivia(lexer);

    size_t start = lexer->cursor;
    size_t line = lexer->line;
    size_t column = lexer->column;

    if (is_at_end(lexer)) {
        return make_token(
            lexer, TOKEN_EOF, start, line, column
        );
    }

    char c = peek(lexer);

    if (is_identifier_start(c))
        return scan_identifier(lexer, start, line, column);

    if (isdigit((unsigned char)c))
        return scan_number(lexer, start, line, column);

    if (c == '"'){
        advance(lexer);
        int valid = 1;
        while (!is_at_end(lexer) && peek(lexer) != '"'){
            char ch = peek(lexer);
            if (ch == '\n'){
                valid = 0;
                advance(lexer);
                continue;
            }
            if (ch == '\\'){
                advance(lexer);
                if (is_at_end(lexer)){
                    valid = 0;
                    break;
                }
                char esc = peek(lexer);
                advance(lexer);
                if (esc == 'x'){
                    for (int i = 0; i < 2; i++){
                        if (is_at_end(lexer) || !isxdigit((unsigned char)peek(lexer))){
                            valid = 0;
                            break;
                        }
                        advance(lexer);
                    }
                } else if (esc != 'n' && esc != 'r' && esc != 't' && esc != '\\' &&
                           esc != '"' && esc != '\'' && esc != '0'){
                    valid = 0;
                }
                continue;
            }
            advance(lexer);
        }
        if (is_at_end(lexer)){
            return make_token(lexer, TOKEN_INVALID, start, line, column);
        }
        advance(lexer);
        return make_token(lexer, valid ? TOKEN_STRING : TOKEN_INVALID, start, line, column);
    }

    if (c == '\''){
        advance(lexer);
        int valid = 1;
        if (is_at_end(lexer) || peek(lexer) == '\n' || peek(lexer) == '\''){
            valid = 0;
        } else if (peek(lexer) == '\\'){
            advance(lexer);
            if (is_at_end(lexer)){
                valid = 0;
            } else {
                char esc = peek(lexer);
                advance(lexer);
                if (esc == 'x'){
                    for (int i = 0; i < 2; i++){
                        if (is_at_end(lexer) || !isxdigit((unsigned char)peek(lexer))){
                            valid = 0;
                            break;
                        }
                        advance(lexer);
                    }
                } else if (esc != 'n' && esc != 'r' && esc != 't' && esc != '\\' &&
                           esc != '"' && esc != '\'' && esc != '0'){
                    valid = 0;
                }
            }
        } else {
            advance(lexer);
            /* Exactly one byte: a multibyte UTF-8 character or a
             * second byte here means this was not a char literal. */
            if (!is_at_end(lexer) && peek(lexer) != '\'')
                valid = 0;
        }
        if (valid){
            if (is_at_end(lexer) || peek(lexer) != '\'')
                valid = 0;
            else
                advance(lexer);
        } else {
            while (!is_at_end(lexer) && peek(lexer) != '\'' && peek(lexer) != '\n')
                advance(lexer);
            if (!is_at_end(lexer) && peek(lexer) == '\'')
                advance(lexer);
        }
        return make_token(lexer, valid ? TOKEN_CHARLIT : TOKEN_INVALID, start, line, column);
    }

    advance(lexer);

    switch (c) {
        case '?': return make_token(lexer, TOKEN_QUESTION, start, line, column);
        case '+': return make_token(lexer, TOKEN_PLUS, start, line, column);
        case '-':
            if (match(lexer, '>'))
                return make_token(lexer, TOKEN_ARROW, start, line, column);

            return make_token(lexer, TOKEN_MINUS, start, line, column);

        case '*': return make_token(lexer, TOKEN_STAR, start, line, column);
        case '%': return make_token(lexer, TOKEN_PERCENT, start, line, column);
        case '/': return make_token(lexer, TOKEN_SLASH, start, line, column);
        case '^': return make_token(lexer, TOKEN_CARET, start, line, column);
        case '=':
            if (match(lexer, '>'))
                return make_token(lexer, TOKEN_FATARROW, start, line, column);
            if (match(lexer, '='))
                return make_token(lexer, TOKEN_EQ, start, line, column);
            return make_token(lexer, TOKEN_ASSIGN, start, line, column);

        case '!':
            if (match(lexer, '='))
                return make_token(lexer, TOKEN_NEQ, start, line, column);
            return make_token(lexer, TOKEN_NOT, start, line, column);

        case '&':
            if (match(lexer, '&'))
                return make_token(lexer, TOKEN_AND, start, line, column);
            return make_token(lexer, TOKEN_AMP, start, line, column);

        case '|':
            if (match(lexer, '|'))
                return make_token(lexer, TOKEN_OR, start, line, column);
            return make_token(lexer, TOKEN_INVALID, start, line, column);

        case '<':
            if (match(lexer, '='))
                return make_token(lexer, TOKEN_LE, start, line, column);
            return make_token(lexer, TOKEN_LT, start, line, column);

        case '>':
            if (match(lexer, '='))
                return make_token(lexer, TOKEN_GE, start, line, column);
            return make_token(lexer, TOKEN_GT, start, line, column);

        case '(': return make_token(lexer, TOKEN_LPAREN, start, line, column);
        case ')': return make_token(lexer, TOKEN_RPAREN, start, line, column);
        case '[': return make_token(lexer, TOKEN_LBRACKET, start, line, column);
        case ']': return make_token(lexer, TOKEN_RBRACKET, start, line, column);
        case '{': return make_token(lexer, TOKEN_LBRACE, start, line, column);
        case '}': return make_token(lexer, TOKEN_RBRACE, start, line, column);

        case ':': return make_token(lexer, TOKEN_COLON, start, line, column);
        case ';': return make_token(lexer, TOKEN_SEMICOLON, start, line, column);
        case '.':
            if (peek(lexer) == '.'){
                advance(lexer);
                return make_token(lexer, TOKEN_DOTDOT, start, line, column);
            }
            return make_token(lexer, TOKEN_DOT, start, line, column);
        case ',': return make_token(lexer, TOKEN_COMMA, start, line, column);

        default:
            return make_token(lexer, TOKEN_INVALID, start, line, column);
    }
}
