/*
 * Farx - Parser public API.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_PARSER_H
#define FARX_PARSER_H

#include "farx.h"
#include "lexer/lexer.h"
#include "ast/ast.h"
#include "parser/parser_internal.h"

/* Parse a token array into a Program (arena-allocated AST).
   Returns NULL only on catastrophic failure; syntax errors are
   accumulated in `errs` with file:line:col positions. */
Program *ps_parse(const TokenArray *ta, const char *file, Arena *a, Errors *errs);

#endif
