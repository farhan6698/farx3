/*
 * Farx - Parser: expressions, lambdas, patterns and string
 * interpolation. Pratt-style precedence climbing with Swift-like
 * line-sensitivity: a binary operator must sit on the same line as its
 * left operand unless the expression is inside parentheses/brackets,
 * which makes semicolon-free code unambiguous.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "parser_internal.h"

static Expr *parse_primary(Parser *p);
Expr *parse_match_expr(Parser *p);

/* ------------------------------------------------------------------ */
/* Precedence table.                                                   */
/* ------------------------------------------------------------------ */
typedef struct {
    TokenKind kind;
    int prec;
    bool right;
    enum { BO_NONE, BO_LOGIC, BO_TYPE } special;
} BinOp;

static const BinOp BINOPS[] = {
    {TK_OROR,    1,  false, BO_LOGIC},
    {TK_OR,      1,  false, BO_LOGIC},
    {TK_ANDAND,  2,  false, BO_LOGIC},
    {TK_AND,     2,  false, BO_LOGIC},
    {TK_DOTDOT,  3,  false, BO_NONE },
    {TK_DOTDOTEQ,3,  false, BO_NONE },
    {TK_EQ,      4,  false, BO_NONE },
    {TK_NEQ,     4,  false, BO_NONE },
    {TK_LT,      5,  false, BO_NONE },
    {TK_GT,      5,  false, BO_NONE },
    {TK_LTE,     5,  false, BO_NONE },
    {TK_GTE,     5,  false, BO_NONE },
    {TK_IS,      5,  false, BO_TYPE },
    {TK_AS,      5,  false, BO_TYPE },
    {TK_PIPE,    6,  false, BO_NONE },
    {TK_CARET,   7,  false, BO_NONE },
    {TK_AMP,     8,  false, BO_NONE },
    {TK_SHL,     9,  false, BO_NONE },
    {TK_SHR,     9,  false, BO_NONE },
    {TK_PLUS,    10, false, BO_NONE },
    {TK_MINUS,   10, false, BO_NONE },
    {TK_STAR,    11, false, BO_NONE },
    {TK_SLASH,   11, false, BO_NONE },
    {TK_PERCENT, 11, false, BO_NONE },
    {TK_POW,     12, true,  BO_NONE },
    {TK_EOF,     0,  false, BO_NONE }
};

static const BinOp *binop_lookup(TokenKind k) {
    for (const BinOp *b = BINOPS; b->prec; b++)
        if (b->kind == k) return b;
    return NULL;
}

static bool is_assign_op(TokenKind k) {
    return k == TK_ASSIGN || k == TK_PLUSEQ || k == TK_MINUSEQ || k == TK_STAREQ ||
           k == TK_SLASHEQ || k == TK_PERCENTEQ || k == TK_AMPEQ || k == TK_PIPEEQ ||
           k == TK_CARETEQ || k == TK_SHLEQ || k == TK_SHREQ;
}

/* ------------------------------------------------------------------ */
/* String literal helpers.                                             */
/* ------------------------------------------------------------------ */
static char escape_char(char c) {
    switch (c) {
    case 'n': return '\n';
    case 't': return '\t';
    case 'r': return '\r';
    case '0': return '\0';
    case '\\': return '\\';
    case '"': return '"';
    case '{': return '{';
    case '}': return '}';
    default: return c;
    }
}

/* Unescape a raw string slice into an arena copy. */
static char *unescape(Arena *a, const char *s, int len) {
    char *out = arena_alloc(a, (size_t)len + 1);
    int o = 0;
    for (int i = 0; i < len; i++) {
        char c = s[i];
        if (c == '\\' && i + 1 < len) {
            out[o++] = escape_char(s[i + 1]);
            i++;
        } else if (c == '{' && i + 1 < len && s[i + 1] == '{') {
            out[o++] = '{';
            i++;
        } else if (c == '}' && i + 1 < len && s[i + 1] == '}') {
            out[o++] = '}';
            i++;
        } else {
            out[o++] = c;
        }
    }
    out[o] = 0;
    return out;
}

static Expr *parse_hole_expr(Parser *p, const char *src, int len, int parent_line) {
    /* Tokenize + parse the interpolation hole as a standalone expression. */
    char *buf = arena_strndup(p->a, src, (size_t)len);
    TokenArray ta;
    Errors sub_errs;
    memset(&sub_errs, 0, sizeof(sub_errs));
    lx_tokenize(buf, p->file, p->a, &ta, &sub_errs);
    for (int i = 0; i < ta.len; i++) {
        ta.items[i].line += parent_line - 1;
    }
    for (int i = 0; i < sub_errs.len; i++)
        err_add(p->errs, p->file, sub_errs.items[i].line + parent_line - 1,
                sub_errs.items[i].col, "%s", sub_errs.items[i].msg);
    errors_free(&sub_errs);

    Parser sub;
    memset(&sub, 0, sizeof(sub));
    sub.tokens = ta.items;
    sub.len = ta.len;
    sub.file = p->file;
    sub.a = p->a;
    sub.errs = p->errs;
    sub.last_line = 1;

    Expr *e = NULL;
    if (!ps_check(&sub, TK_EOF)) {
        e = ps_expression(&sub);
        if (!ps_check(&sub, TK_EOF)) {
            const Token *t = ps_peek(&sub, 0);
            ps_error_at(&sub, t, "unexpected %s in string interpolation", ps_tok_desc(t, p->a));
        }
    }
    da_free(&ta);
    return e;
}

/* Rewrite a string token into either a plain (unescaped) string or an
   interpolation expression with text and hole parts. */
void ps_process_string_literal(Parser *p, Expr *e) {
    const char *s = e->as.str_lit.raw;
    int len = e->as.str_lit.len;

    /* does the string contain an interpolation hole? */
    bool has_hole = false;
    for (int i = 0; i < len; i++) {
        if (s[i] == '\\') { i++; continue; }
        if (s[i] == '{' && (i + 1 >= len || s[i + 1] != '{')) { has_hole = true; break; }
    }
    if (!has_hole) {
        e->as.str_lit.raw = unescape(p->a, s, len);
        e->as.str_lit.len = (int)strlen(e->as.str_lit.raw);
        return;
    }

    Expr *interp = ast_expr(EX_INTERP, e->line, e->col, p->a);
    Expr **parts = NULL;
    int np = 0, cap = 0;

    StrBuf text;
    sb_init(&text);
    int i = 0;
    while (i < len) {
        char c = s[i];
        if (c == '\\' && i + 1 < len) {
            sb_putc(&text, escape_char(s[i + 1]));
            i += 2;
            continue;
        }
        if (c == '{' && i + 1 < len && s[i + 1] == '{') {
            sb_putc(&text, '{');
            i += 2;
            continue;
        }
        if (c == '}' && i + 1 < len && s[i + 1] == '}') {
            sb_putc(&text, '}');
            i += 2;
            continue;
        }
        if (c == '{' && !(i + 1 >= len || s[i + 1] == '"' || s[i + 1] == '{')) {
            /* flush text part */
            if (text.len > 0) {
                Expr *te = ast_expr(EX_STRING, e->line, e->col, p->a);
                te->as.str_lit.raw = sb_drain(p->a, &text);
                te->as.str_lit.len = (int)strlen(te->as.str_lit.raw);
                if (np >= cap) { cap = cap ? cap * 2 : 4; parts = xrealloc(parts, (size_t)cap * sizeof(Expr *)); }
                parts[np++] = te;
            }
            /* find matching brace, respecting nested strings/braces */
            int depth = 1, j = i + 1;
            while (j < len && depth > 0) {
                char d = s[j];
                if (d == '\\') { j += 2; continue; }
                if (d == '"') {
                    j++;
                    while (j < len && s[j] != '"') {
                        if (s[j] == '\\') j++;
                        j++;
                    }
                    j++;
                    continue;
                }
                if (d == '{') depth++;
                else if (d == '}') depth--;
                j++;
            }
            if (depth != 0) {
                err_add(p->errs, p->file, e->line, e->col, "unterminated '{' in interpolated string");
                break;
            }
            Expr *hole = parse_hole_expr(p, s + i + 1, j - i - 2, e->line);
            if (hole) {
                if (np >= cap) { cap = cap ? cap * 2 : 4; parts = xrealloc(parts, (size_t)cap * sizeof(Expr *)); }
                parts[np++] = hole;
            }
            i = j;
            continue;
        }
        sb_putc(&text, c);
        i++;
    }
    if (text.len > 0) {
        Expr *te = ast_expr(EX_STRING, e->line, e->col, p->a);
        te->as.str_lit.raw = sb_drain(p->a, &text);
        te->as.str_lit.len = (int)strlen(te->as.str_lit.raw);
        if (np >= cap) { cap = cap ? cap * 2 : 4; parts = xrealloc(parts, (size_t)cap * sizeof(Expr *)); }
        parts[np++] = te;
    }
    sb_free(&text);

    interp->as.interp.parts = parts;
    interp->as.interp.count = np;
    *e = *interp;
}

/* ------------------------------------------------------------------ */
/* Primary expressions.                                                */
/* ------------------------------------------------------------------ */
static Expr *parse_array_or_map(Parser *p, const Token *lb) {
    if (ps_check(p, TK_RBRACKET)) {
        ps_advance(p);
        return ast_expr(EX_ARRAY, lb->line, lb->col, p->a);
    }
    if (ps_check(p, TK_COLON) && ps_peek(p, 1)->kind == TK_RBRACKET) {
        ps_advance(p); /* : */
        ps_advance(p); /* ] */
        Expr *e = ast_expr(EX_MAP, lb->line, lb->col, p->a);
        return e;
    }
    const Token *first = ps_peek(p, 0);
    const Token *second = ps_peek(p, 1);
    bool is_map = ((first->kind == TK_STRING || first->kind == TK_IDENT) && second->kind == TK_COLON);

    if (is_map) {
        Expr *e = ast_expr(EX_MAP, lb->line, lb->col, p->a);
        MapPair *pairs = NULL;
        int n = 0, cap = 0;
        while (!ps_check(p, TK_RBRACKET) && !ps_check(p, TK_EOF)) {
            const Token *kt = ps_advance(p);
            char *key;
            if (kt->kind == TK_STRING) {
                Expr ke; memset(&ke, 0, sizeof(ke));
                ke.kind = EX_STRING;
                ke.line = kt->line; ke.col = kt->col;
                ke.as.str_lit.raw = kt->start;
                ke.as.str_lit.len = kt->len;
                ps_process_string_literal(p, &ke);
                key = (char *)ke.as.str_lit.raw;
            } else {
                key = arena_strndup(p->a, kt->start, (size_t)kt->len);
            }
            ps_expect(p, TK_COLON, "':' after map key");
            Expr *val = ps_expression(p);
            if (n >= cap) { cap = cap ? cap * 2 : 4; pairs = xrealloc(pairs, (size_t)cap * sizeof(MapPair)); }
            pairs[n].key = key;
            pairs[n].val = val;
            n++;
            if (!ps_match(p, TK_COMMA)) break;
        }
        ps_expect(p, TK_RBRACKET, "']' to close map literal");
        e->as.map.pairs = pairs;
        e->as.map.count = n;
        return e;
    }

    Expr *e = ast_expr(EX_ARRAY, lb->line, lb->col, p->a);
    Expr **elems = NULL;
    int n = 0, cap = 0;
    while (!ps_check(p, TK_RBRACKET) && !ps_check(p, TK_EOF)) {
        Expr *el = ps_expression(p);
        if (n >= cap) { cap = cap ? cap * 2 : 4; elems = xrealloc(elems, (size_t)cap * sizeof(Expr *)); }
        elems[n++] = el;
        if (!ps_match(p, TK_COMMA)) break;
    }
    ps_expect(p, TK_RBRACKET, "']' to close array literal");
    e->as.array.elems = elems;
    e->as.array.count = n;
    return e;
}

static Stmt *stmts_to_block_expr_stmt(Parser *p, Stmt *block) {
    /* wrap a statement block so it can act as an expression body */
    Stmt *b = block; /* keep the ST_BLOCK; callers inspect it via EX_BLOCK below */
    (void)b;
    return block;
}

static Expr *block_to_expr(Parser *p, Stmt *block) {
    Expr *e = ast_expr(EX_BLOCK, block->line, block->col, p->a);
    e->as.block.stmts = block->as.block.stmts;
    e->as.block.count = block->as.block.count;
    (void)stmts_to_block_expr_stmt;
    return e;
}

static Expr *parse_lambda_body(Parser *p, Param *params, int nparams, const Token *arrow) {
    Expr *e = ast_expr(EX_LAMBDA, arrow->line, arrow->col, p->a);
    e->as.lambda.params = params;
    e->as.lambda.param_count = nparams;
    if (ps_check(p, TK_LBRACE)) {
        e->as.lambda.body = block_to_expr(p, ps_block(p));
        e->as.lambda.is_block = true;
    } else {
        e->as.lambda.body = ps_expression(p);
    }
    return e;
}

/* Try to interpret `( ... )` as a lambda parameter list. */
static Expr *try_parse_paren_lambda(Parser *p, const Token *lp) {
    int pos, errlen, last_line;
    ps_snapshot(p, &pos, &errlen, &last_line);

    ps_advance(p); /* ( */
    Param *params = NULL;
    int np = 0, cap = 0;
    bool ok = true;

    if (!ps_check(p, TK_RPAREN)) {
        do {
            const Token *t = ps_peek(p, 0);
            if (t->kind != TK_IDENT) { ok = false; break; }
            ps_advance(p);
            TypeExpr *typ = NULL;
            if (ps_match(p, TK_COLON)) typ = ps_type(p);
            if (np >= cap) { cap = cap ? cap * 2 : 4; params = xrealloc(params, (size_t)cap * sizeof(Param)); }
            params[np] = *ast_param(arena_strndup(p->a, t->start, (size_t)t->len), typ, p->a);
            np++;
        } while (ps_match(p, TK_COMMA));
    }
    if (ok) ps_expect(p, TK_RPAREN, "')'");
    if (ok && !ps_check(p, TK_FATARROW)) ok = false;

    if (!ok) {
        free(params);
        ps_restore(p, pos, errlen, last_line);
        return NULL;
    }
    const Token *arrow = ps_advance(p); /* => */
    for (int i = 0; i < np; i++) params[i].decl = NULL;
    Expr *lam = parse_lambda_body(p, params, np, arrow);
    lam->line = lp->line;
    lam->col = lp->col;
    return lam;
}

static Expr *parse_primary(Parser *p) {
    const Token *t = ps_peek(p, 0);
    switch (t->kind) {
    case TK_INT: {
        ps_advance(p);
        Expr *e = ast_expr(EX_INT, t->line, t->col, p->a);
        e->as.int_lit.v = t->int_val;
        return e;
    }
    case TK_FLOAT: {
        ps_advance(p);
        Expr *e = ast_expr(EX_FLOAT, t->line, t->col, p->a);
        e->as.float_lit.v = t->float_val;
        return e;
    }
    case TK_STRING: {
        ps_advance(p);
        Expr *e = ast_expr(EX_STRING, t->line, t->col, p->a);
        e->as.str_lit.raw = t->start;
        e->as.str_lit.len = t->len;
        ps_process_string_literal(p, e);
        return e;
    }
    case TK_TRUE: case TK_FALSE: {
        ps_advance(p);
        Expr *e = ast_expr(EX_BOOL, t->line, t->col, p->a);
        e->as.bool_lit.v = t->kind == TK_TRUE;
        return e;
    }
    case TK_NIL: {
        ps_advance(p);
        return ast_expr(EX_NIL, t->line, t->col, p->a);
    }
    case TK_IDENT: {
        ps_advance(p);
        Expr *e = ast_expr(EX_IDENT, t->line, t->col, p->a);
        e->as.ident.name = arena_strndup(p->a, t->start, (size_t)t->len);
        return e;
    }
    case TK_SPAWN: {
        ps_advance(p);
        Expr *e = ast_expr(EX_IDENT, t->line, t->col, p->a);
        e->as.ident.name = "spawn";
        return e;
    }
    case TK_SELF: {
        ps_advance(p);
        return ast_expr(EX_SELF, t->line, t->col, p->a);
    }
    case TK_NEW: {
        ps_advance(p);
        Expr *e = ast_expr(EX_NEW, t->line, t->col, p->a);
        const Token *cn = ps_expect(p, TK_IDENT, "class name after 'new'");
        if (cn->kind == TK_IDENT) e->as.new.name = arena_strndup(p->a, cn->start, (size_t)cn->len);
        if (ps_check(p, TK_LPAREN)) {
            ps_advance(p);
            Expr **args = NULL;
            int n = 0, cap = 0;
            if (!ps_check(p, TK_RPAREN)) {
                do {
                    Expr *a = ps_expression(p);
                    if (n >= cap) { cap = cap ? cap * 2 : 4; args = xrealloc(args, (size_t)cap * sizeof(Expr *)); }
                    args[n++] = a;
                } while (ps_match(p, TK_COMMA));
            }
            ps_expect(p, TK_RPAREN, "')' after constructor arguments");
            e->as.new.args = args;
            e->as.new.arg_count = n;
        }
        return e;
    }
    case TK_SUPER: {
        ps_advance(p);
        ps_expect(p, TK_DOT, "'.' after 'super'");
        const Token *mn = ps_expect(p, TK_IDENT, "method name after 'super.'");
        Expr *e = ast_expr(EX_SUPER, t->line, t->col, p->a);
        if (mn->kind == TK_IDENT) e->as.super.name = arena_strndup(p->a, mn->start, (size_t)mn->len);
        ps_expect(p, TK_LPAREN, "'(' after super method name");
        Expr **args = NULL;
        int n = 0, cap = 0;
        if (!ps_check(p, TK_RPAREN)) {
            do {
                Expr *a = ps_expression(p);
                if (n >= cap) { cap = cap ? cap * 2 : 4; args = xrealloc(args, (size_t)cap * sizeof(Expr *)); }
                args[n++] = a;
            } while (ps_match(p, TK_COMMA));
        }
        ps_expect(p, TK_RPAREN, "')' after super arguments");
        e->as.super.args = args;
        e->as.super.arg_count = n;
        e->as.super.is_init = e->as.super.name && strcmp(e->as.super.name, "init") == 0;
        return e;
    }
    case TK_LPAREN: {
        Expr *lam = try_parse_paren_lambda(p, t);
        if (lam) return lam;
        ps_advance(p); /* ( */
        p->paren_depth++;
        Expr *inner = ps_expression(p);
        p->paren_depth--;
        ps_expect(p, TK_RPAREN, "')' to close expression");
        return inner;
    }
    case TK_LBRACKET:
        ps_advance(p);
        p->paren_depth++;
        {
            Expr *e = parse_array_or_map(p, t);
            p->paren_depth--;
            return e;
        }
    case TK_IF: {
        /* if-expression: if cond { e } else { e }
           Farx 3.0:  wenn cond dann e sonst e   (word form) */
        ps_advance(p);
        Expr *e = ast_expr(EX_IF, t->line, t->col, p->a);
        e->as.if_expr.cond = ps_expression(p);
        if (ps_check(p, TK_LBRACE)) {
            e->as.if_expr.then_b = ps_block(p);
        } else {
            ps_match(p, TK_THEN); /* optional 'dann' in expression form */
            if (ps_check(p, TK_LBRACE)) {
                e->as.if_expr.then_b = ps_block(p);
            } else {
                Stmt *ts = ast_stmt(ST_EXPR, t->line, t->col, p->a);
                ts->as.expr.e = ps_expression(p);
                e->as.if_expr.then_b = ts;
            }
        }
        if (ps_match(p, TK_ELSE)) {
            if (ps_check(p, TK_IF)) {
                Stmt *es = ast_stmt(ST_EXPR, t->line, t->col, p->a);
                es->as.expr.e = parse_primary(p);
                e->as.if_expr.else_b = es;
            } else if (ps_check(p, TK_LBRACE)) {
                e->as.if_expr.else_b = ps_block(p);
            } else {
                Stmt *es = ast_stmt(ST_EXPR, t->line, t->col, p->a);
                es->as.expr.e = ps_expression(p);
                e->as.if_expr.else_b = es;
            }
        } else if (!p->had_error) {
            err_add(p->errs, p->file, t->line, t->col, "'if' expression requires an 'else' branch");
        }
        return e;
    }
    case TK_MATCH:
        return parse_match_expr(p);
    default:
        ps_error_at(p, t, "unexpected %s in expression", ps_tok_desc(t, p->a));
        ps_advance(p);
        return ast_expr(EX_NIL, t->line, t->col, p->a);
    }
}

/* ------------------------------------------------------------------ */
/* Postfix: calls, members, indexing.                                  */
/* ------------------------------------------------------------------ */
static Expr **parse_args(Parser *p, int *count, const Token *lparen) {
    Expr **args = NULL;
    int n = 0, cap = 0;
    p->paren_depth++;
    if (!ps_check(p, TK_RPAREN)) {
        do {
            Expr *a;
            const Token *t0 = ps_peek(p, 0);
            const Token *t1 = ps_peek(p, 1);
            if (t0->kind == TK_IDENT && t1->kind == TK_FATARROW) {
                /* single-parameter lambda sugar: x => expr */
                ps_advance(p);
                const Token *arrow = ps_advance(p);
                Param *params = arena_alloc(p->a, sizeof(Param));
                memset(params, 0, sizeof(Param));
                params[0].name = arena_strndup(p->a, t0->start, (size_t)t0->len);
                a = parse_lambda_body(p, params, 1, arrow);
                a->line = t0->line;
            } else {
                a = ps_expression(p);
            }
            if (n >= cap) { cap = cap ? cap * 2 : 4; args = xrealloc(args, (size_t)cap * sizeof(Expr *)); }
            args[n++] = a;
            if (!ps_match(p, TK_COMMA)) break;
        } while (!ps_check(p, TK_EOF));
    }
    ps_expect(p, TK_RPAREN, "')' to close argument list");
    p->paren_depth--;
    (void)lparen;
    *count = n;
    return args;
}

static Expr *ps_postfix(Parser *p) {
    Expr *e = parse_primary(p);
    for (;;) {
        const Token *t = ps_peek(p, 0);
        if (t->kind == TK_DOT) {
            ps_advance(p);
            const Token *name = ps_peek(p, 0);
            /* keywords that are also method names stay usable as members
               (e.g. the German join method 'verbinde') */
            if (name->kind == TK_LINK && name->len == 8 &&
                memcmp(name->start, "verbinde", 8) == 0) {
                ps_advance(p);
                Expr *m = ast_expr(EX_MEMBER, t->line, t->col, p->a);
                m->as.member.obj = e;
                m->as.member.name = "verbinde";
                e = m;
                continue;
            }
            /* a keyword that is directly CALLED is a valid member/method name:
               2d.warte(30), liste.und(...), ai.warte(...) etc. Block keywords
               (fertig/sonst/fall/dann) stay reserved for statements. */
            bool kw_method_call = name->kind != TK_IDENT &&
                ps_peek(p, 1)->kind == TK_LPAREN &&
                name->kind != TK_DONE && name->kind != TK_ELSE &&
                name->kind != TK_CASE && name->kind != TK_THEN &&
                name->kind != TK_EOF && name->kind != TK_RBRACE &&
                name->kind != TK_RBRACKET && name->kind != TK_RPAREN &&
                name->kind != TK_DOT && name->kind != TK_COMMA &&
                name->kind != TK_SEMI;
            if (name->kind == TK_IDENT || kw_method_call) ps_advance(p);
            else { ps_error_at(p, name, "expected member name after '.'"); ps_advance(p); }
            Expr *m = ast_expr(EX_MEMBER, t->line, t->col, p->a);
            m->as.member.obj = e;
            if (name->kind == TK_IDENT || kw_method_call)
                m->as.member.name = arena_strndup(p->a, name->start, (size_t)name->len);
            e = m;
        } else if (t->kind == TK_LPAREN) {
            ps_advance(p);
            Expr *c = ast_expr(EX_CALL, t->line, t->col, p->a);
            int n;
            Expr **args = parse_args(p, &n, t);
            c->as.call.callee = e;
            c->as.call.args = args;
            c->as.call.arg_count = n;
            e = c;
        } else if (t->kind == TK_LBRACKET) {
            ps_advance(p);
            p->paren_depth++;
            Expr *idx = ps_expression(p);
            p->paren_depth--;
            ps_expect(p, TK_RBRACKET, "']' after index");
            Expr *ix = ast_expr(EX_INDEX, t->line, t->col, p->a);
            ix->as.index.obj = e;
            ix->as.index.idx = idx;
            e = ix;
        } else {
            break;
        }
    }
    return e;
}

/* ------------------------------------------------------------------ */
/* Unary operators.                                                    */
/* ------------------------------------------------------------------ */
Expr *ps_unary(Parser *p) {
    const Token *t = ps_peek(p, 0);
    /* single-parameter lambda sugar: x => expr */
    if (t->kind == TK_IDENT && ps_peek(p, 1)->kind == TK_FATARROW) {
        ps_advance(p); /* ident */
        const Token *arrow = ps_advance(p); /* => */
        Param *params = arena_alloc(p->a, sizeof(Param));
        memset(params, 0, sizeof(Param));
        params[0].name = arena_strndup(p->a, t->start, (size_t)t->len);
        Expr *lam = parse_lambda_body(p, params, 1, arrow);
        lam->line = t->line;
        lam->col = t->col;
        return lam;
    }
    if (t->kind == TK_MINUS || t->kind == TK_BANG || t->kind == TK_NOT || t->kind == TK_TILDE) {
        ps_advance(p);
        Expr *operand = ps_unary(p);
        if (t->kind == TK_MINUS && operand->kind == EX_INT) {
            operand->as.int_lit.v = -operand->as.int_lit.v;
            operand->line = t->line;
            return operand;
        }
        if (t->kind == TK_MINUS && operand->kind == EX_FLOAT) {
            operand->as.float_lit.v = -operand->as.float_lit.v;
            operand->line = t->line;
            return operand;
        }
        Expr *e = ast_expr(EX_UNARY, t->line, t->col, p->a);
        e->as.un.op = t->kind == TK_NOT ? TK_BANG : t->kind;
        e->as.un.e = operand;
        return e;
    }
    if (t->kind == TK_AWAIT) {
        ps_advance(p);
        Expr *e = ast_expr(EX_AWAIT, t->line, t->col, p->a);
        e->as.await.e = ps_unary(p);
        return e;
    }
    return ps_postfix(p);
}

/* ------------------------------------------------------------------ */
/* Precedence climbing.                                                */
/* ------------------------------------------------------------------ */
Expr *ps_expr_prec(Parser *p, int min_prec) {
    Expr *left = ps_unary(p);
    for (;;) {
        /* assignment: target op value (right associative) */
        const Token *at = ps_peek(p, 0);
        if (min_prec == 0 && is_assign_op(at->kind)) {
            if (p->paren_depth == 0 && at->line != p->last_line) break;
            ps_advance(p);
            Expr *rhs = ps_expr_prec(p, 0);
            if (left->kind != EX_IDENT && left->kind != EX_INDEX && left->kind != EX_MEMBER) {
                err_add(p->errs, p->file, at->line, at->col, "invalid assignment target");
            }
            Expr *e = ast_expr(EX_ASSIGN, at->line, at->col, p->a);
            e->as.assign.op = at->kind;
            e->as.assign.target = left;
            e->as.assign.value = rhs;
            left = e;
            continue;
        }

        const BinOp *op = binop_lookup(at->kind);
        if (!op || op->prec < min_prec) break;
        if (p->paren_depth == 0 && at->line != p->last_line) break; /* same-line rule */

        ps_advance(p);
        Expr *right;
        if (op->special == BO_TYPE) {
            right = NULL;
        } else {
            right = ps_expr_prec(p, op->right ? op->prec : op->prec + 1);
        }

        Expr *e;
        if (op->special == BO_LOGIC) {
            e = ast_expr(EX_LOGICAL, at->line, at->col, p->a);
            e->as.logic.op = op->kind == TK_ANDAND || op->kind == TK_AND ? TK_ANDAND : TK_OROR;
            e->as.logic.l = left;
            e->as.logic.r = right;
        } else if (op->special == BO_TYPE) {
            TypeExpr *typ = ps_type(p);
            e = ast_expr(at->kind == TK_IS ? EX_IS : EX_AS, at->line, at->col, p->a);
            if (at->kind == TK_IS) { e->as.is.e = left; e->as.is.typ = typ; }
            else { e->as.as.e = left; e->as.as.typ = typ; }
        } else {
            e = ast_expr(EX_BINARY, at->line, at->col, p->a);
            e->as.bin.op = op->kind;
            e->as.bin.l = left;
            e->as.bin.r = right;
        }
        left = e;
    }
    return left;
}

Expr *ps_expression(Parser *p) {
    return ps_expr_prec(p, 0);
}

/* ------------------------------------------------------------------ */
/* Match arms and patterns.                                            */
/* ------------------------------------------------------------------ */
static Pattern *ps_pattern(Parser *p) {
    const Token *t = ps_peek(p, 0);
    if (t->kind == TK_IS) {
        ps_advance(p);
        Pattern *pt = ast_pattern(PT_TYPE, t->line, p->a);
        pt->typ = ps_type(p);
        return pt;
    }
    if (t->kind == TK_MINUS &&
        (ps_peek(p, 1)->kind == TK_INT || ps_peek(p, 1)->kind == TK_FLOAT)) {
        ps_advance(p);
        Expr *lit = parse_primary(p);
        if (lit->kind == EX_INT) lit->as.int_lit.v = -lit->as.int_lit.v;
        else lit->as.float_lit.v = -lit->as.float_lit.v;
        Pattern *pt = ast_pattern(PT_LITERAL, t->line, p->a);
        pt->literal = lit;
        return pt;
    }
    if (t->kind == TK_INT || t->kind == TK_FLOAT || t->kind == TK_STRING ||
        t->kind == TK_TRUE || t->kind == TK_FALSE || t->kind == TK_NIL) {
        Expr *lit = parse_primary(p);
        Pattern *pt = ast_pattern(PT_LITERAL, t->line, p->a);
        pt->literal = lit;
        return pt;
    }
    if (t->kind == TK_LBRACKET) {
        ps_advance(p);
        Pattern *pt = ast_pattern(PT_ARRAY, t->line, p->a);
        Pattern **elems = NULL;
        int n = 0, cap = 0;
        while (!ps_check(p, TK_RBRACKET) && !ps_check(p, TK_EOF)) {
            if (ps_match(p, TK_DOTDOT)) {
                pt->has_rest = true;
                const Token *rb = ps_peek(p, 0);
                if (rb->kind == TK_IDENT) {
                    ps_advance(p);
                    pt->rest_bind = arena_strndup(p->a, rb->start, (size_t)rb->len);
                    if (pt->rest_bind && strcmp(pt->rest_bind, "_") == 0) pt->rest_bind = NULL;
                }
                break;
            }
            Pattern *el = ps_pattern(p);
            if (n >= cap) { cap = cap ? cap * 2 : 4; elems = xrealloc(elems, (size_t)cap * sizeof(Pattern *)); }
            elems[n++] = el;
            if (!ps_match(p, TK_COMMA)) break;
        }
        ps_expect(p, TK_RBRACKET, "']' to close array pattern");
        pt->elems = elems;
        pt->elem_count = n;
        return pt;
    }
    if (t->kind == TK_IDENT) {
        ps_advance(p);
        char *name = arena_strndup(p->a, t->start, (size_t)t->len);
        if (strcmp(name, "_") == 0) return ast_pattern(PT_WILDCARD, t->line, p->a);
        Pattern *pt = ast_pattern(PT_BINDING, t->line, p->a);
        pt->bind = name;
        return pt;
    }
    ps_error_at(p, t, "expected pattern, found %s", ps_tok_desc(t, p->a));
    ps_advance(p);
    return ast_pattern(PT_WILDCARD, t->line, p->a);
}

Expr *parse_match_expr(Parser *p) {
    const Token *t = ps_advance(p); /* match */
    Expr *e = ast_expr(EX_MATCH, t->line, t->col, p->a);
    e->as.match.subject = ps_expression(p);
    ps_expect(p, TK_LBRACE, "'{' to start match arms");
    MatchArm *arms = NULL;
    int n = 0, cap = 0;
    while (!ps_check(p, TK_RBRACE) && !ps_check(p, TK_EOF)) {
        MatchArm *arm = ast_match_arm(t->line, p->a);
        Pattern **pats = NULL;
        int pc = 0, pcap = 0;
        do {
            Pattern *pt = ps_pattern(p);
            if (pc >= pcap) { pcap = pcap ? pcap * 2 : 4; pats = xrealloc(pats, (size_t)pcap * sizeof(Pattern *)); }
            pats[pc++] = pt;
        } while (ps_match(p, TK_PIPE));
        arm->patterns = pats;
        arm->pattern_count = pc;
        if (ps_match(p, TK_IF)) arm->guard = ps_expression(p);
        const Token *arrow = ps_expect(p, TK_FATARROW, "'=>' after match pattern");
        (void)arrow;
        if (ps_check(p, TK_LBRACE)) arm->body = block_to_expr(p, ps_block(p));
        else arm->body = ps_expression(p);
        if (n >= cap) { cap = cap ? cap * 2 : 4; arms = xrealloc(arms, (size_t)cap * sizeof(MatchArm)); }
        arms[n++] = *arm;
        ps_match(p, TK_COMMA);
    }
    ps_expect(p, TK_RBRACE, "'}' to close match expression");
    e->as.match.arms = arms;
    e->as.match.arm_count = n;
    return e;
}
