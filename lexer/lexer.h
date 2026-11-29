/*
 * Farx - Lexer / tokenizer.
 *
 * Converts Farx source text into a flat token stream. All tokens keep
 * exact line:col coordinates which flow through the whole pipeline so
 * errors and stack traces point at real source locations.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_LEXER_H
#define FARX_LEXER_H

#include "farx.h"

typedef enum {
    TK_EOF = 0,
    TK_ERR,

    /* literals */
    TK_IDENT, TK_INT, TK_FLOAT, TK_STRING,

    /* keywords */
    TK_FN, TK_LET, TK_CONST, TK_IF, TK_ELSE, TK_WHILE, TK_FOR, TK_IN, TK_LOOP,
    TK_BREAK, TK_CONTINUE, TK_RETURN, TK_MATCH, TK_STRUCT, TK_CLASS, TK_EXTENDS,
    TK_NEW, TK_SELF, TK_SUPER, TK_IMPORT, TK_FROM, TK_AS, TK_IS, TK_ASYNC,
    TK_AWAIT, TK_SPAWN, TK_THROW, TK_TRY, TK_CATCH, TK_FINALLY, TK_PRIVATE,
    TK_TRUE, TK_FALSE, TK_NIL, TK_AND, TK_OR, TK_NOT,

    /* Farx 3.0 word-block keywords (no braces, no indentation rules) */
    TK_DONE,    /* fertig / done            - closes every block   */
    TK_THEN,    /* dann / then               - opens if body        */
    TK_DO,      /* mach / do                 - opens while body     */
    TK_TIMES,   /* mal / times               - repeat counter       */
    TK_REPEAT,  /* wiederhole / repeat       - counted loop         */
    TK_TO,      /* bis / to                  - range end            */
    TK_STEP,    /* schritt / step            - loop step size       */
    TK_WITH,    /* mit / with                - param list / bridge  */
    TK_SET,     /* setze / set               - word assignment      */
    TK_CHOOSE,  /* waehle / choose           - switch statement     */
    TK_CASE,    /* fall / case               - switch arm           */
    TK_LINK,    /* verbinde / link           - bridge: connect      */
    TK_EMIT,    /* sende / send              - bridge: emit event   */
    TK_UNLINK,  /* trenne / unlink           - bridge: disconnect   */

    /* operators / punctuation */
    TK_PLUS, TK_MINUS, TK_STAR, TK_SLASH, TK_PERCENT, TK_POW,
    TK_ASSIGN, TK_EQ, TK_NEQ, TK_LT, TK_GT, TK_LTE, TK_GTE,
    TK_ANDAND, TK_OROR, TK_BANG, TK_AMP, TK_PIPE, TK_CARET, TK_TILDE,
    TK_SHL, TK_SHR,
    TK_PLUSEQ, TK_MINUSEQ, TK_STAREQ, TK_SLASHEQ, TK_PERCENTEQ, TK_AMPEQ,
    TK_PIPEEQ, TK_CARETEQ, TK_SHLEQ, TK_SHREQ,
    TK_ARROW,   /* -> */
    TK_FATARROW,/* => */
    TK_DOTDOT,  /* .. */
    TK_DOTDOTEQ,/* ..= */
    TK_DOT, TK_COMMA, TK_COLON, TK_SEMI,
    TK_LPAREN, TK_RPAREN, TK_LBRACKET, TK_RBRACKET, TK_LBRACE, TK_RBRACE
} TokenKind;

typedef struct {
    TokenKind kind;
    const char *start; /* pointer into source */
    int len;
    i64 int_val;
    f64 float_val;
    int line, col;
} Token;

typedef struct {
    Token *items;
    int len, cap;
} TokenArray;

/* Tokenize `source`. Returns false on lex errors (details in errs). */
bool lx_tokenize(const char *source, const char *file, Arena *arena,
                 TokenArray *out, Errors *errs);

/* Human readable token name (for debugging / --dump-tokens). */
const char *lx_token_name(TokenKind k);

/* Debug dump of a token array. */
void lx_dump_tokens(const TokenArray *ta, FILE *out);

#endif
