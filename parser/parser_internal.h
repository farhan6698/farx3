/*
 * Farx - Parser internal state, shared between parser.c (statements)
 * and parser_expr.c (expressions / patterns).
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_PARSER_INTERNAL_H
#define FARX_PARSER_INTERNAL_H

#include "ast/ast.h"

typedef struct Parser {
    const Token *tokens;
    int len;
    int pos;
    const char *file;
    Arena *a;
    Errors *errs;
    int paren_depth;   /* ( [ nesting: suppresses the "same line" rule   */
    int last_line;     /* line of the previously consumed token          */
    bool had_error;    /* set after a syntax error to damp cascades      */
    int pending_gt;    /* synthesized '>' from a consumed '>>'           */
    Token synth_gt;
    const Token *gt_source;
} Parser;

/* token stream helpers (parser.c) */
const Token *ps_peek(Parser *p, int ahead);
const Token *ps_prev(Parser *p);
bool ps_check(Parser *p, TokenKind k);
bool ps_match(Parser *p, TokenKind k);
const Token *ps_advance(Parser *p);
const Token *ps_expect(Parser *p, TokenKind k, const char *what);
void ps_error_at(Parser *p, const Token *t, const char *fmt, ...);
void ps_sync(Parser *p);
void ps_snapshot(const Parser *p, int *pos, int *errlen, int *last_line);
void ps_restore(Parser *p, int pos, int errlen, int last_line);
void ps_end_statement(Parser *p);
char *ps_tok_desc(const Token *t, Arena *a);

/* statements (parser.c) */
Stmt *ps_statement(Parser *p);
Stmt *ps_block(Parser *p);
Stmt *ps_body(Parser *p);       /* Farx 3.0: {...} or word block to 'fertig' */
Stmt *ps_body2(Parser *p, bool require_done); /* stops before fertig/sonst */
Stmt *ps_declaration(Parser *p);
TypeExpr *ps_type(Parser *p);
Program *ps_parse(const TokenArray *ta, const char *file, Arena *a, Errors *errs);

/* Farx 3.0 word-statement parsers (parser_farx3.c) */
Stmt *ps3_set(Parser *p);          /* setze x auf y            */
Stmt *ps3_bridge(Parser *p);       /* verbinde/sende/trenne    */
Stmt *ps3_repeat(Parser *p);       /* wiederhole n mal         */
Stmt *ps3_for_from_to(Parser *p);  /* fuer x von a bis b       */
Stmt *ps3_choose(Parser *p);       /* waehle x / fall / sonst  */

/* expressions (parser_expr.c) */
Expr *ps_expression(Parser *p);
Expr *ps_expr_prec(Parser *p, int min_prec);
Expr *ps_unary(Parser *p);
void ps_process_string_literal(Parser *p, Expr *e);

#endif
