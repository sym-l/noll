/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */

#ifndef TOKENIZER_H_
#define TOKENIZER_H_
#include <stddef.h>


/* Token definitions and lexer interface. 2026-12-09.
 * Today We finished the
 * first milestone of Lexer implementation */

typedef enum {
    TOKEN_EOF,        /* End of input */
    TOKEN_INVALID,    /* Invalid token */
    TOKEN_IDENT,      /* Identifier */
    TOKEN_NUMBER,     /* Numeric literal */

    TOKEN_FN,         /* fn */
    TOKEN_EXTERN,     /* extern */
    TOKEN_STRUCT,     /* struct */
    TOKEN_UNION,      /* union */
    TOKEN_ENUM,       /* enum */
    TOKEN_STRING,     /* "..." */
    TOKEN_CHARLIT,    /* '.' */
    TOKEN_LET,        /* let */
    TOKEN_RETURN,     /* return */

    TOKEN_PLUS,       /* + */
    TOKEN_MINUS,      /* - */
    TOKEN_STAR,       /* * */
    TOKEN_SLASH,      /* / */
    TOKEN_CARET,      /* ^ */
    TOKEN_PERCENT,    /* % */

    TOKEN_ASSIGN,     /* = */
    TOKEN_ARROW,      /* -> */

    TOKEN_EQ,         /* == */
    TOKEN_NEQ,        /* != */
    TOKEN_LT,         /* < */
    TOKEN_LE,         /* <= */
    TOKEN_GT,         /* > */
    TOKEN_GE,         /* >= */

    TOKEN_LPAREN,     /* ( */
    TOKEN_RPAREN,     /* ) */
    TOKEN_LBRACE,    /* { */
    TOKEN_LBRACKET,   /* [ */
    TOKEN_RBRACKET,   /* ] */
    TOKEN_RBRACE,     /* } */
    TOKEN_COLON,      /* : */
    TOKEN_SEMICOLON,  /* ; */
    TOKEN_COMMA,       /* , */
    TOKEN_DOT,         /* . */
    TOKEN_DOTDOT,      /* .. */
    TOKEN_DOTDOTEQ,    /* ..= */

    // conditional things
    TOKEN_IF,       /* if */
    TOKEN_ELSE,     /* else */
    TOKEN_WHILE,
    TOKEN_MATCH,
    TOKEN_IMPORT,
    TOKEN_PUB,
    TOKEN_DEFER,
    TOKEN_QUESTION,
    TOKEN_FATARROW,
    TOKEN_FOR,
    TOKEN_BREAK,
    TOKEN_CONTINUE,    /* while */
    TOKEN_TRUE,     /* true */
    TOKEN_FALSE,    /* false */

    TOKEN_NOT,      /* ! */
    TOKEN_AMP,      /* & */
    TOKEN_NULL,     /* null */
    TOKEN_AND,      /* && */
    TOKEN_OR        /* || */
} TokenKind;

// Struct of a Token
typedef struct {
    TokenKind kind;       //  Token type
    const char *start;    //  Pointer to the first character in the source
    size_t length;        //  Number of characters in the token
    size_t line;          //  1-based source line
    size_t column;        //  1-based source column
} Token;

// Struct of lexer
typedef struct {
    const char *source;
    size_t cursor;
    size_t line;
    size_t column;
} Lexer;


// lexer functions

void lexer_init(Lexer *lexer, const char *source);
Token lexer_next_token(Lexer *lexer);


#endif // TOKENIZER_H_
