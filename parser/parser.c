/*
 * Farx - Parser: token stream helpers, statements and declarations.
 *
 * The parser is a hand-written recursive descent parser with a Pratt
 * expression sub-parser (parser_expr.c). It supports error recovery:
 * after a syntax error it skips to the next statement boundary so a
 * single compile shows every problem, not just the first.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "parser_internal.h"
#include <stdarg.h>

/* ------------------------------------------------------------------ */
/* Token helpers.                                                      */
/* ------------------------------------------------------------------ */
const Token *ps_peek(Parser *p, int ahead) {
    if (ahead == 0 && p->pending_gt > 0) return &p->synth_gt;
    if (ahead == 1 && p->pending_gt > 0 && p->pos < p->len && &p->tokens[p->pos] == p->gt_source)
        return &p->synth_gt;
    int i = p->pos + ahead;
    if (i >= p->len) i = p->len - 1; /* EOF */
    return &p->tokens[i];
}
const Token *ps_prev(Parser *p) {
    int i = p->pos - 1;
    if (i < 0) i = 0;
    return &p->tokens[i];
}
bool ps_check(Parser *p, TokenKind k) { return ps_peek(p, 0)->kind == k; }
bool ps_match(Parser *p, TokenKind k) {
    if (ps_check(p, k)) { ps_advance(p); return true; }
    return false;
}
const Token *ps_advance(Parser *p) {
    if (p->pending_gt > 0) {
        p->pending_gt--;
        p->last_line = p->synth_gt.line;
        return &p->synth_gt;
    }
    const Token *t = ps_peek(p, 0);
    if (t->kind != TK_EOF) {
        p->pos++;
        p->last_line = t->line;
    }
    return t;
}
const Token *ps_expect(Parser *p, TokenKind k, const char *what) {
    const Token *t = ps_peek(p, 0);
    /* `>>` closes two generic argument lists at once */
    if (t->kind == TK_SHR && k == TK_GT) {
        p->synth_gt = *t;
        p->synth_gt.kind = TK_GT;
        p->synth_gt.len = 1;
        p->gt_source = t;
        p->pending_gt = 1;
        p->pos++; /* consume the real >> token */
        p->last_line = t->line;
        return &p->synth_gt;
    }
    if (t->kind == k) { ps_advance(p); return t; }
    if (!p->had_error)
        ps_error_at(p, t, "expected %s, found %s", what, ps_tok_desc(t, p->a));
    ps_advance(p);
    return t;
}
char *ps_tok_desc(const Token *t, Arena *a) {
    if (t->kind == TK_IDENT) return arena_strdup(a, t->start[0] ? arena_strndup(a, t->start, (size_t)t->len) : "identifier");
    if (t->kind == TK_STRING) {
        StrBuf sb; sb_init(&sb);
        sb_printf(&sb, "string \"%.*s\"", t->len, t->start);
        char *r = sb_drain(a, &sb);
        return r;
    }
    if (t->kind == TK_INT) { char *b = arena_alloc(a, 32); snprintf(b, 32, "number %lld", (long long)t->int_val); return b; }
    if (t->kind == TK_FLOAT) { char *b = arena_alloc(a, 32); snprintf(b, 32, "number %g", t->float_val); return b; }
    return arena_strdup(a, lx_token_name(t->kind));
}

void ps_error_at(Parser *p, const Token *t, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    StrBuf sb; sb_init(&sb);
    sb_vprintf(&sb, fmt, ap);
    va_end(ap);
    err_add(p->errs, p->file, t->line, t->col, "%s", sb.data ? sb.data : "");
    sb_free(&sb);
    p->had_error = true;
}

/* Skip to the next statement boundary after a syntax error. */
void ps_sync(Parser *p) {
    int depth = 0;
    while (!ps_check(p, TK_EOF)) {
        TokenKind k = ps_peek(p, 0)->kind;
        if (k == TK_LBRACE) depth++;
        else if (k == TK_RBRACE) {
            if (depth == 0) return; /* let caller handle brace */
            depth--;
        } else if (k == TK_DONE && depth == 0) {
            ps_advance(p);
            return;
        } else if (k == TK_SEMI && depth == 0) {
            ps_advance(p);
            return;
        } else if (depth == 0 &&
                   (k == TK_FN || k == TK_LET || k == TK_CONST || k == TK_IF ||
                    k == TK_WHILE || k == TK_FOR || k == TK_LOOP || k == TK_CLASS ||
                    k == TK_STRUCT || k == TK_RETURN || k == TK_IMPORT ||
                    k == TK_REPEAT || k == TK_CHOOSE || k == TK_SET ||
                    k == TK_LINK || k == TK_EMIT || k == TK_UNLINK)) {
            return; /* next statement starts here */
        }
        ps_advance(p);
    }
}

void ps_snapshot(const Parser *p, int *pos, int *errlen, int *last_line) {
    *pos = p->pos; *errlen = p->errs->len; *last_line = p->last_line;
}
void ps_restore(Parser *p, int pos, int errlen, int last_line) {
    p->pos = pos; p->last_line = last_line;
    /* drop speculative diagnostics */
    while (p->errs->len > errlen) {
        free(p->errs->items[--p->errs->len].msg);
    }
    p->had_error = false;
}

void ps_end_statement(Parser *p) {
    while (ps_match(p, TK_SEMI)) {}
}

/* ------------------------------------------------------------------ */
/* Types.                                                              */
/* ------------------------------------------------------------------ */
TypeExpr *ps_type(Parser *p) {
    const Token *t = ps_peek(p, 0);
    if (t->kind == TK_IDENT) {
        ps_advance(p);
        char *name = arena_strndup(p->a, t->start, (size_t)t->len);
        /* Fn(T1, T2) -> R — bilingual type name (EN: Fn / DE: Funktion) */
        if ((strcmp(name, "Fn") == 0 || strcmp(name, "Funktion") == 0) &&
            ps_check(p, TK_LPAREN)) {
            /* Fn(T1, T2) -> R */
            ps_advance(p);
            TypeExpr *ptypes[64];
            int np = 0;
            if (!ps_check(p, TK_RPAREN)) {
                do {
                    if (np < 64) ptypes[np++] = ps_type(p);
                    else { ps_error_at(p, ps_peek(p, 0), "too many parameter types in Fn type"); ps_advance(p); }
                } while (ps_match(p, TK_COMMA));
            }
            ps_expect(p, TK_RPAREN, "')' after Fn parameter types");
            TypeExpr *ret = NULL;
            if (ps_match(p, TK_ARROW)) ret = ps_type(p);
            TypeExpr *fn = ast_type_fn(NULL, np, ret, t->line, p->a);
            if (np > 0) {
                TypeExpr **arr = arena_alloc(p->a, sizeof(TypeExpr *) * (size_t)np);
                memcpy(arr, ptypes, sizeof(TypeExpr *) * (size_t)np);
                fn->params = arr;
                fn->param_count = np;
            }
            return fn;
        }
        TypeExpr *ty = ast_type_named(name, t->line, p->a);
        if (ps_check(p, TK_LT)) {
            /* generic arguments, e.g. Array<String>, Map<String, Int> */
            ps_advance(p);
            TypeExpr *gens[64];
            int ng = 0;
            do {
                if (ng < 64) gens[ng++] = ps_type(p);
            } while (ps_match(p, TK_COMMA));
            ps_expect(p, TK_GT, "'>' after generic arguments");
            TypeExpr **arr = arena_alloc(p->a, sizeof(TypeExpr *) * (size_t)ng);
            memcpy(arr, gens, sizeof(TypeExpr *) * (size_t)ng);
            ty->gen = arr;
            ty->gen_count = ng;
        }
        return ty;
    }
    ps_error_at(p, t, "expected a type, found %s", ps_tok_desc(t, p->a));
    ps_advance(p);
    return ast_type_named("<error>", t->line, p->a);
}

/* ------------------------------------------------------------------ */
/* Declarations.                                                       */
/* ------------------------------------------------------------------ */
static Param *parse_params(Parser *p, int *count) {
    Param *params = NULL;
    int n = 0, cap = 0;
    ps_expect(p, TK_LPAREN, "'(' after function name");
    if (!ps_check(p, TK_RPAREN)) {
        do {
            const Token *t = ps_expect(p, TK_IDENT, "parameter name");
            if (!t || t->kind != TK_IDENT) break;
            char *pname = arena_strndup(p->a, t->start, (size_t)t->len);
            TypeExpr *pt = NULL;
            if (ps_match(p, TK_COLON)) pt = ps_type(p);
            if (n >= cap) { cap = cap ? cap * 2 : 4; params = xrealloc(params, (size_t)cap * sizeof(Param)); }
            params[n] = *ast_param(pname, pt, p->a);
            n++;
        } while (ps_match(p, TK_COMMA));
    }
    ps_expect(p, TK_RPAREN, "')' after parameters");
    *count = n;
    return params;
}

/* Farx 3.0 word parameters:  mit a, b   /   mit a und b
   The list ends at 'dann', at '->' (return type) or when the body
   starts on the next line. */
static Param *parse_params_word(Parser *p, int *count) {
    Param *params = NULL;
    int n = 0, cap = 0;
    for (;;) {
        const Token *t = ps_peek(p, 0);
        if (t->kind != TK_IDENT) break;
        ps_advance(p);
        char *pname = arena_strndup(p->a, t->start, (size_t)t->len);
        TypeExpr *pt = NULL;
        if (ps_match(p, TK_COLON)) pt = ps_type(p);
        if (n >= cap) { cap = cap ? cap * 2 : 4; params = xrealloc(params, (size_t)cap * sizeof(Param)); }
        params[n] = *ast_param(pname, pt, p->a);
        n++;
        /* separator: comma or 'und' - both must sit on the same line */
        const Token *nx = ps_peek(p, 0);
        if ((nx->kind == TK_COMMA || nx->kind == TK_AND) && nx->line == t->line) {
            ps_advance(p);
            continue;
        }
        break;
    }
    *count = n;
    return params;
}

static FnDecl *parse_fn_rest(Parser *p, const Token *name_tok, bool is_async, bool is_private) {
    FnDecl *fn = ast_fndecl(arena_strndup(p->a, name_tok->start, (size_t)name_tok->len), name_tok->line, p->a);
    fn->is_async = is_async;
    fn->is_private = is_private;

    if (ps_check(p, TK_LT)) {
        ps_advance(p);
        const char *gens[64]; int ng = 0;
        do {
            const Token *g = ps_expect(p, TK_IDENT, "generic parameter name");
            if (g->kind == TK_IDENT && ng < 64) gens[ng++] = arena_strndup(p->a, g->start, (size_t)g->len);
        } while (ps_match(p, TK_COMMA));
        ps_expect(p, TK_GT, "'>' after generic parameters");
        fn->generics = arena_alloc(p->a, sizeof(char *) * (size_t)ng);
        memcpy(fn->generics, gens, sizeof(char *) * (size_t)ng);
        fn->generic_count = ng;
    }

    int pc = 0;
    Param *params = NULL;
    if (ps_match(p, TK_WITH)) {
        /* Farx 3.0:  funktion add mit a, b  [dann] body ... fertig */
        params = parse_params_word(p, &pc);
        fn->params = params;
        fn->param_count = pc;
        if (ps_match(p, TK_ARROW)) fn->ret = ps_type(p);
        ps_match(p, TK_THEN); /* optional 'dann' before the body */
        fn->body = ps_body(p);
        return fn;
    }
    if (ps_check(p, TK_LPAREN)) {
        params = parse_params(p, &pc);
    } else {
        /* Farx 3.0 parameterless word form: funk name ... fertig */
        params = NULL;
        pc = 0;
    }
    fn->params = params;
    fn->param_count = pc;

    if (ps_match(p, TK_ARROW)) fn->ret = ps_type(p);

    /* Lambdas inside expressions can reuse parse_fn_rest via bodies that
       are blocks; a declaration always has a block body. */
    if (ps_check(p, TK_LBRACE)) {
        fn->body = ps_block(p);
    } else if (ps_check(p, TK_DONE) || ps_peek(p, 0)->line != name_tok->line) {
        /* Farx 3.0 word body: statements on the following lines up to
           'fertig' (classic one-line lambdas keep working). */
        fn->body = ps_body(p);
    } else {
        ps_error_at(p, ps_peek(p, 0), "expected function body '{' or a word body");
        fn->body = ast_stmt(ST_BLOCK, name_tok->line, name_tok->col, p->a);
    }
    return fn;
}

static FieldDecl *parse_field(Parser *p, bool is_const, bool is_private) {
    const Token *t = ps_expect(p, TK_IDENT, "field name");
    if (t->kind != TK_IDENT) return NULL;
    FieldDecl *f = ast_field(is_const, arena_strndup(p->a, t->start, (size_t)t->len), NULL, NULL, t->line, p->a);
    f->decl = arena_alloc(p->a, sizeof(Decl));
    memset(f->decl, 0, sizeof(Decl));
    f->decl->kind = DK_FIELD;
    f->decl->name = f->name;
    f->decl->is_const = is_const;
    f->decl->is_private = is_private;
    f->decl->owner = f;
    if (ps_match(p, TK_COLON)) f->typ = ps_type(p);
    if (ps_match(p, TK_ASSIGN)) f->default_expr = ps_expression(p);
    return f;
}

static Stmt *parse_class(Parser *p, const Token *name_tok, bool is_private) {
    ClassDecl *cls = ast_classdecl(arena_strndup(p->a, name_tok->start, (size_t)name_tok->len), name_tok->line, p->a);
    cls->is_private = is_private;
    if (ps_match(p, TK_EXTENDS)) {
        const Token *s = ps_expect(p, TK_IDENT, "super class name");
        if (s->kind == TK_IDENT) cls->super_name = arena_strndup(p->a, s->start, (size_t)s->len);
    }
    ps_expect(p, TK_LBRACE, "'{' after class header");
    while (!ps_check(p, TK_RBRACE) && !ps_check(p, TK_EOF)) {
        bool priv = ps_match(p, TK_PRIVATE);
        if (ps_match(p, TK_LET) || ps_match(p, TK_CONST)) {
            bool is_const = ps_prev(p)->kind == TK_CONST;
            FieldDecl *f = parse_field(p, is_const, priv);
            if (f) {
                cls->fields = xrealloc(cls->fields, sizeof(FieldDecl) * (size_t)(cls->field_count + 1));
                cls->fields[cls->field_count++] = *f;
            }
            ps_end_statement(p);
        } else if (ps_check(p, TK_FN)) {
            const Token *fk = ps_advance(p);
            (void)fk;
            const Token *mn = ps_expect(p, TK_IDENT, "method name");
            if (mn->kind != TK_IDENT) break;
            FnDecl *m = parse_fn_rest(p, mn, false, priv);
            cls->methods = xrealloc(cls->methods, sizeof(FnDecl *) * (size_t)(cls->method_count + 1));
            cls->methods[cls->method_count++] = m;
        } else if (ps_match(p, TK_ASYNC)) {
            const Token *mn = ps_expect(p, TK_IDENT, "method name");
            if (mn->kind != TK_IDENT) break;
            if (!ps_check(p, TK_FN)) { ps_error_at(p, mn, "expected 'fn' after 'async'"); break; }
            ps_advance(p);
            FnDecl *m = parse_fn_rest(p, mn, true, priv);
            cls->methods = xrealloc(cls->methods, sizeof(FnDecl *) * (size_t)(cls->method_count + 1));
            cls->methods[cls->method_count++] = m;
        } else {
            const Token *t = ps_peek(p, 0);
            ps_error_at(p, t, "expected field or method in class body, found %s", ps_tok_desc(t, p->a));
            ps_advance(p);
        }
    }
    ps_expect(p, TK_RBRACE, "'}' to close class body");
    Stmt *s = ast_stmt(ST_CLASS, name_tok->line, name_tok->col, p->a);
    s->as.class_s.cls = cls;
    return s;
}

static Stmt *parse_struct(Parser *p, const Token *name_tok, bool is_private) {
    StructDecl *st = ast_structdecl(arena_strndup(p->a, name_tok->start, (size_t)name_tok->len), name_tok->line, p->a);
    st->is_private = is_private;
    ps_expect(p, TK_LBRACE, "'{' after struct name");
    while (!ps_check(p, TK_RBRACE) && !ps_check(p, TK_EOF)) {
        bool priv = ps_match(p, TK_PRIVATE);
        if (ps_match(p, TK_LET) || ps_match(p, TK_CONST)) {
            bool is_const = ps_prev(p)->kind == TK_CONST;
            FieldDecl *f = parse_field(p, is_const, priv);
            if (f) {
                st->fields = xrealloc(st->fields, sizeof(FieldDecl) * (size_t)(st->field_count + 1));
                st->fields[st->field_count++] = *f;
            }
            ps_end_statement(p);
        } else {
            const Token *t = ps_peek(p, 0);
            ps_error_at(p, t, "expected field in struct body, found %s", ps_tok_desc(t, p->a));
            ps_advance(p);
        }
    }
    ps_expect(p, TK_RBRACE, "'}' to close struct body");
    Stmt *s = ast_stmt(ST_STRUCT, name_tok->line, name_tok->col, p->a);
    s->as.struct_s.st = st;
    return s;
}

/* ------------------------------------------------------------------ */
/* Statements.                                                         */
/* ------------------------------------------------------------------ */
Stmt *ps_block(Parser *p) {
    const Token *lb = ps_expect(p, TK_LBRACE, "'{'");
    Stmt *s = ast_stmt(ST_BLOCK, lb->line, lb->col, p->a);
    Stmt **items = NULL; int n = 0, cap = 0;
    while (!ps_check(p, TK_RBRACE) && !ps_check(p, TK_EOF)) {
        int before = p->errs->len;
        Stmt *st = ps_statement(p);
        if (p->errs->len > before) ps_sync(p);
        if (!st) break;
        if (n >= cap) { cap = cap ? cap * 2 : 8; items = xrealloc(items, (size_t)cap * sizeof(Stmt *)); }
        items[n++] = st;
    }
    ps_expect(p, TK_RBRACE, "'}' to close block");
    s->as.block.stmts = items;
    s->as.block.count = n;
    return s;
}

static Stmt *parse_if(Parser *p) {
    const Token *kw = ps_advance(p); /* if / wenn */
    Stmt *s = ast_stmt(ST_IF, kw->line, kw->col, p->a);
    s->as.if_s.cond = ps_expression(p);
    bool brace_then = false;
    if (ps_check(p, TK_LBRACE)) {
        s->as.if_s.then_b = ps_block(p);
        brace_then = true;
    } else {
        ps_expect(p, TK_THEN, "'dann' after the condition");
        s->as.if_s.then_b = ps_body2(p, false); /* stops before sonst */
    }
    if (ps_match(p, TK_ELSE)) {
        if (ps_check(p, TK_IF)) s->as.if_s.else_b = parse_if(p);
        else if (ps_check(p, TK_LBRACE)) s->as.if_s.else_b = ps_block(p);
        else s->as.if_s.else_b = ps_body(p); /* carries the closing fertig */
    } else if (!brace_then) {
        /* word form without sonst: this 'fertig' closes the whole wenn */
        if (ps_peek(p, 0)->kind == TK_DONE) ps_advance(p);
        else if (!p->had_error)
            ps_error_at(p, ps_peek(p, 0), "expected 'fertig' to close 'wenn'");
    }
    return s;
}

static Stmt *parse_while(Parser *p) {
    const Token *kw = ps_advance(p);
    Stmt *s = ast_stmt(ST_WHILE, kw->line, kw->col, p->a);
    s->as.while_s.cond = ps_expression(p);
    if (ps_check(p, TK_LBRACE)) {
        s->as.while_s.body = ps_block(p);
    } else {
        ps_match(p, TK_DO); /* optional 'mach' */
        s->as.while_s.body = ps_body(p);
    }
    return s;
}

static Stmt *parse_for(Parser *p) {
    const Token *kw = ps_peek(p, 0);
    /* Farx 3.0:  fuer x von 1 bis 10 [schritt s] ... fertig */
    if (kw->kind == TK_FOR && ps_peek(p, 1)->kind == TK_IDENT &&
        ps_peek(p, 2)->kind == TK_FROM)
        return ps3_for_from_to(p);
    kw = ps_advance(p);
    Stmt *s = ast_stmt(ST_FOR, kw->line, kw->col, p->a);
    const Token *var = ps_expect(p, TK_IDENT, "loop variable name");
    if (var->kind == TK_IDENT) s->as.for_s.var = arena_strndup(p->a, var->start, (size_t)var->len);
    ps_expect(p, TK_IN, "'in' after loop variable");
    s->as.for_s.iter = ps_expression(p);
    if (ps_check(p, TK_LBRACE)) {
        s->as.for_s.body = ps_block(p);
    } else {
        ps_match(p, TK_DO); /* optional 'mach' */
        s->as.for_s.body = ps_body(p);
    }
    s->as.for_s.decl = arena_alloc(p->a, sizeof(Decl));
    memset(s->as.for_s.decl, 0, sizeof(Decl));
    s->as.for_s.decl->kind = DK_VAR;
    s->as.for_s.decl->name = s->as.for_s.var;
    s->as.for_s.decl->is_const = true;
    return s;
}

static Stmt *parse_try(Parser *p) {
    const Token *kw = ps_advance(p);
    Stmt *s = ast_stmt(ST_TRY, kw->line, kw->col, p->a);
    s->as.try_s.body = ps_block(p);
    CatchClause *catches = NULL; int nc = 0, cap = 0;
    while (ps_match(p, TK_CATCH)) {
        const Token *ct = ps_peek(p, 0);
        const char *var = NULL;
        TypeExpr *typ = NULL;
        if (ct->kind == TK_IDENT) { ps_advance(p); var = arena_strndup(p->a, ct->start, (size_t)ct->len); }
        if (ps_match(p, TK_COLON)) typ = ps_type(p);
        if (nc >= cap) { cap = cap ? cap * 2 : 2; catches = xrealloc(catches, (size_t)cap * sizeof(CatchClause)); }
        catches[nc] = *ast_catch(var, typ, ct->line, p->a);
        catches[nc].block = ps_block(p);
        nc++;
    }
    s->as.try_s.catches = catches;
    s->as.try_s.catch_count = nc;
    if (ps_match(p, TK_FINALLY)) s->as.try_s.finally_b = ps_block(p);
    if (nc == 0 && !s->as.try_s.finally_b)
        ps_error_at(p, kw, "'try' needs at least one 'catch' or a 'finally' block");
    return s;
}

Stmt *ps_statement(Parser *p) {
    const Token *t = ps_peek(p, 0);
    switch (t->kind) {
    case TK_IF: return parse_if(p);
    case TK_WHILE: return parse_while(p);
    case TK_FOR: return parse_for(p);
    case TK_REPEAT: return ps3_repeat(p);
    case TK_CHOOSE: return ps3_choose(p);
    case TK_SET: return ps3_set(p);
    case TK_LINK: case TK_EMIT: case TK_UNLINK: return ps3_bridge(p);
    case TK_LOOP: {
        ps_advance(p);
        Stmt *s = ast_stmt(ST_LOOP, t->line, t->col, p->a);
        if (ps_check(p, TK_LBRACE)) {
            s->as.loop_s.body = ps_block(p);
        } else {
            s->as.loop_s.body = ps_body(p);
        }
        return s;
    }
    case TK_BREAK: case TK_CONTINUE: {
        ps_advance(p);
        Stmt *s = ast_stmt(t->kind == TK_BREAK ? ST_BREAK : ST_CONTINUE, t->line, t->col, p->a);
        ps_end_statement(p);
        return s;
    }
    case TK_RETURN: {
        ps_advance(p);
        Stmt *s = ast_stmt(ST_RETURN, t->line, t->col, p->a);
        /* value only when an expression starts on the SAME line */
        const Token *nx = ps_peek(p, 0);
        bool starts_expr =
            nx->kind == TK_INT || nx->kind == TK_FLOAT || nx->kind == TK_STRING ||
            nx->kind == TK_IDENT || nx->kind == TK_LPAREN || nx->kind == TK_LBRACKET ||
            nx->kind == TK_MINUS || nx->kind == TK_BANG || nx->kind == TK_TILDE ||
            nx->kind == TK_NOT || nx->kind == TK_TRUE || nx->kind == TK_FALSE ||
            nx->kind == TK_NIL || nx->kind == TK_IF || nx->kind == TK_MATCH ||
            nx->kind == TK_SELF || nx->kind == TK_SUPER || nx->kind == TK_NEW ||
            nx->kind == TK_AWAIT || nx->kind == TK_SPAWN;
        if (starts_expr && nx->line == t->line) s->as.return_s.e = ps_expression(p);
        ps_end_statement(p);
        return s;
    }
    case TK_THROW: {
        ps_advance(p);
        Stmt *s = ast_stmt(ST_THROW, t->line, t->col, p->a);
        s->as.throw_s.e = ps_expression(p);
        ps_end_statement(p);
        return s;
    }
    case TK_TRY: return parse_try(p);
    case TK_LBRACE: return ps_block(p);
    case TK_LET: case TK_CONST: case TK_FN: case TK_ASYNC:
        /* local declarations are valid statements */
        return ps_declaration(p);
    case TK_SEMI: {
        ps_advance(p);
        return ast_stmt(ST_EMPTY, t->line, t->col, p->a);
    }
    default: {
        Expr *e = ps_expression(p);
        Stmt *s = ast_stmt(ST_EXPR, t->line, t->col, p->a);
        s->as.expr.e = e;
        ps_end_statement(p);
        return s;
    }
    }
}

Stmt *ps_declaration(Parser *p) {
    const Token *t = ps_peek(p, 0);
    bool is_private = false;
    if (t->kind == TK_PRIVATE) { ps_advance(p); is_private = true; t = ps_peek(p, 0); }
    bool is_async = false;
    if (t->kind == TK_ASYNC && ps_peek(p, 1)->kind == TK_FN) { ps_advance(p); is_async = true; t = ps_peek(p, 0); }

    switch (t->kind) {
    case TK_FN: {
        ps_advance(p);
        const Token *name = ps_expect(p, TK_IDENT, "function name");
        if (name->kind != TK_IDENT) { ps_sync(p); return ast_stmt(ST_EMPTY, t->line, t->col, p->a); }
        FnDecl *fn = parse_fn_rest(p, name, is_async, is_private);
        Stmt *s = ast_stmt(ST_FN, t->line, t->col, p->a);
        s->as.fn_s.fn = fn;
        return s;
    }
    case TK_LET: case TK_CONST: {
        ps_advance(p);
        bool is_const = t->kind == TK_CONST;
        const Token *name = ps_expect(p, TK_IDENT, "variable name");
        if (name->kind != TK_IDENT) { ps_sync(p); return ast_stmt(ST_EMPTY, t->line, t->col, p->a); }
        Stmt *s = ast_stmt(ST_LET, t->line, t->col, p->a);
        s->as.let.name = arena_strndup(p->a, name->start, (size_t)name->len);
        s->as.let.is_const = is_const;
        if (ps_match(p, TK_COLON)) s->as.let.typ = ps_type(p);
        if (ps_match(p, TK_ASSIGN)) s->as.let.init = ps_expression(p);
        Decl *d = arena_alloc(p->a, sizeof(Decl));
        memset(d, 0, sizeof(Decl));
        d->kind = DK_VAR;
        d->name = s->as.let.name;
        d->typexpr = s->as.let.typ;
        d->is_const = is_const;
        d->is_private = is_private;
        s->as.let.decl = d;
        ps_end_statement(p);
        return s;
    }
    case TK_CLASS: {
        ps_advance(p);
        const Token *name = ps_expect(p, TK_IDENT, "class name");
        if (name->kind != TK_IDENT) { ps_sync(p); return ast_stmt(ST_EMPTY, t->line, t->col, p->a); }
        return parse_class(p, name, is_private);
    }
    case TK_STRUCT: {
        ps_advance(p);
        const Token *name = ps_expect(p, TK_IDENT, "struct name");
        if (name->kind != TK_IDENT) { ps_sync(p); return ast_stmt(ST_EMPTY, t->line, t->col, p->a); }
        return parse_struct(p, name, is_private);
    }
    case TK_IMPORT: {
        ps_advance(p);
        const Token *mod = ps_expect(p, TK_IDENT, "module name after 'import'");
        Stmt *s = ast_stmt(ST_IMPORT, t->line, t->col, p->a);
        s->as.import.from_style = false;
        if (mod->kind == TK_IDENT) s->as.import.module = arena_strndup(p->a, mod->start, (size_t)mod->len);
        ps_end_statement(p);
        return s;
    }
    case TK_FROM: {
        ps_advance(p);
        const Token *mod = ps_expect(p, TK_IDENT, "module name after 'from'");
        ps_expect(p, TK_IMPORT, "'import' after module name");
        Stmt *s = ast_stmt(ST_IMPORT, t->line, t->col, p->a);
        s->as.import.from_style = true;
        if (mod->kind == TK_IDENT) s->as.import.module = arena_strndup(p->a, mod->start, (size_t)mod->len);
        const char *names[64]; int nn = 0;
        do {
            const Token *nm = ps_expect(p, TK_IDENT, "name to import");
            if (nm->kind == TK_IDENT && nn < 64) names[nn++] = arena_strndup(p->a, nm->start, (size_t)nm->len);
        } while (ps_match(p, TK_COMMA));
        s->as.import.names = arena_alloc(p->a, sizeof(char *) * (size_t)nn);
        memcpy(s->as.import.names, names, sizeof(char *) * (size_t)nn);
        s->as.import.name_count = nn;
        ps_end_statement(p);
        return s;
    }
    default:
        return ps_statement(p);
    }
}

Program *ps_parse(const TokenArray *ta, const char *file, Arena *a, Errors *errs) {
    Parser p;
    memset(&p, 0, sizeof(p));
    p.tokens = ta->items;
    p.len = ta->len;
    p.pos = 0;
    p.file = file;
    p.a = a;
    p.errs = errs;
    p.last_line = 1;

    Program *prog = arena_alloc(a, sizeof(Program));
    prog->module_name = "main";
    prog->file = file;
    prog->items = NULL;
    prog->count = 0;

    /* module name = file name without directory/extension */
    const char *base = strrchr(file, '/');
    base = base ? base + 1 : file;
    size_t bl = strlen(base);
    if (bl > 3 && strcmp(base + bl - 3, ".fx") == 0) bl -= 3;
    char *mn = arena_alloc(a, bl + 1);
    memcpy(mn, base, bl);
    mn[bl] = 0;
    prog->module_name = mn;

    while (!ps_check(&p, TK_EOF)) {
        int before = errs->len;
        Stmt *st = ps_declaration(&p);
        if (errs->len > before) {
            ps_sync(&p);
            continue;
        }
        if (st) {
            prog->items = xrealloc(prog->items, sizeof(Stmt *) * (size_t)(prog->count + 1));
            prog->items[prog->count++] = st;
        }
    }
    return prog;
}
