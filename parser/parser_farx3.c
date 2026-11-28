/*
 * Farx 3.0 - word-block syntax: the simple, purely word-based command
 * grammar that makes Farx unlike any other language.
 *
 *   wenn  x > 5 dann   ... fertig
 *   solange x < 9 mach ... fertig
 *   wiederhole 10 mal  ... fertig
 *   fuer i von 1 bis 20 schritt 2  ... fertig
 *   funktion doppelt mit x dann ... fertig
 *   setze punkte auf 0
 *   waehle x
 *     fall 1 dann  ...
 *     sonst        ...
 *   fertig
 *   verbinde "klick" mit start
 *   sende "punkte" mit 5
 *   trenne "klick"
 *
 * Every form desugars into the very same AST the classic brace syntax
 * produces, so the compiler pipeline, the VM and all existing code
 * keep working unchanged.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "parser_internal.h"

/* ------------------------------------------------------------------ */
/* Bodies.                                                             */
/* ------------------------------------------------------------------ */

/* A block body: either { ... } (classic) or a word block that runs to
   fertig / done (Farx 3.0 primary form). With require_done=false the
   block just stops before fertig/sonst (used for the then-branch of
   wenn, whose closing 'fertig' comes after the sonst part). */
Stmt *ps_body2(Parser *p, bool require_done) {
    if (ps_check(p, TK_LBRACE)) return ps_block(p);
    const Token *t0 = ps_peek(p, 0);
    Stmt *s = ast_stmt(ST_BLOCK, t0->line, t0->col, p->a);
    Stmt **items = NULL;
    int n = 0, cap = 0;
    while (!ps_check(p, TK_DONE) && !ps_check(p, TK_EOF) &&
           !ps_check(p, TK_ELSE) && !ps_check(p, TK_RBRACE)) {
        int before = p->errs->len;
        Stmt *st = ps_statement(p);
        if (p->errs->len > before) ps_sync(p);
        if (!st) break;
        if (n >= cap) {
            cap = cap ? cap * 2 : 8;
            items = xrealloc(items, (size_t)cap * sizeof(Stmt *));
        }
        items[n++] = st;
    }
    if (require_done && !ps_match(p, TK_DONE) && !p->had_error)
        ps_error_at(p, ps_peek(p, 0), "expected 'fertig' to close this block");
    s->as.block.stmts = items;
    s->as.block.count = n;
    return s;
}

Stmt *ps_body(Parser *p) {
    return ps_body2(p, true);
}

/* One switch arm body: statements closed by its own fertig, like every
   other Farx block (fall 1 dann ... fertig / sonst ... fertig). */
static Stmt *ps_arm_body(Parser *p) {
    const Token *t0 = ps_peek(p, 0);
    Stmt *s = ast_stmt(ST_BLOCK, t0->line, t0->col, p->a);
    Stmt **items = NULL;
    int n = 0, cap = 0;
    while (!ps_check(p, TK_DONE) && !ps_check(p, TK_EOF) &&
           !ps_check(p, TK_CASE) && !ps_check(p, TK_ELSE) &&
           !ps_check(p, TK_RBRACE)) {
        int before = p->errs->len;
        Stmt *st = ps_statement(p);
        if (p->errs->len > before) ps_sync(p);
        if (!st) break;
        if (n >= cap) {
            cap = cap ? cap * 2 : 8;
            items = xrealloc(items, (size_t)cap * sizeof(Stmt *));
        }
        items[n++] = st;
    }
    /* arm closing: each arm MAY have its own 'fertig' (recommended style).
       An arm may also simply end at the next 'fall' / 'sonst' — both styles
       are accepted, so beginners can write either form. */
    if (ps_check(p, TK_DONE)) {
        ps_match(p, TK_DONE);
    } else if (!ps_check(p, TK_CASE) && !ps_check(p, TK_ELSE) &&
               !ps_check(p, TK_EOF) && !ps_check(p, TK_RBRACE) && !p->had_error) {
        ps_error_at(p, ps_peek(p, 0), "expected 'fertig' to close this fall/sonst part");
    }
    s->as.block.stmts = items;
    s->as.block.count = n;
    return s;
}

/* ------------------------------------------------------------------ */
/* Small AST builders.                                                 */
/* ------------------------------------------------------------------ */
static Expr *eb(Expr *l, TokenKind op, Expr *r, int line, Arena *a) {
    Expr *e = ast_expr(EX_BINARY, line, 0, a);
    e->as.bin.op = op;
    e->as.bin.l = l;
    e->as.bin.r = r;
    return e;
}

static Expr *el(Expr *l, TokenKind op, Expr *r, int line, Arena *a) {
    Expr *e = ast_expr(EX_LOGICAL, line, 0, a);
    e->as.logic.op = op;
    e->as.logic.l = l;
    e->as.logic.r = r;
    return e;
}

static Expr *eint(i64 v, int line, Arena *a) {
    Expr *e = ast_expr(EX_INT, line, 0, a);
    e->as.int_lit.v = v;
    return e;
}

static Expr *eident(const char *name, int line, Arena *a) {
    Expr *e = ast_expr(EX_IDENT, line, 0, a);
    e->as.ident.name = name;
    return e;
}

static Stmt *slet(const char *name, Expr *init, int line, Arena *a) {
    Stmt *s = ast_stmt(ST_LET, line, 0, a);
    s->as.let.name = name;
    s->as.let.init = init;
    Decl *d = arena_alloc(a, sizeof(Decl));
    memset(d, 0, sizeof(Decl));
    d->kind = DK_VAR;
    d->name = name;
    d->is_const = true;
    s->as.let.decl = d;
    return s;
}

static Stmt *sexpr(Expr *e, int line, Arena *a) {
    Stmt *s = ast_stmt(ST_EXPR, line, 0, a);
    s->as.expr.e = e;
    return s;
}

/* call on a module member:  mod.fn(args...)  */
static Expr *emodcall(const char *mod, const char *fn, Expr **args, int argc,
                      int line, Arena *a) {
    Expr *obj = eident(mod, line, a);
    Expr *m = ast_expr(EX_MEMBER, line, 0, a);
    m->as.member.obj = obj;
    m->as.member.name = fn;
    Expr *c = ast_expr(EX_CALL, line, 0, a);
    c->as.call.callee = m;
    c->as.call.args = args;
    c->as.call.arg_count = argc;
    return c;
}

/* ------------------------------------------------------------------ */
/* setze x auf 5      ->   x = 5                                       */
/* ------------------------------------------------------------------ */
Stmt *ps3_set(Parser *p) {
    const Token *kw = ps_advance(p);
    Expr *target = ps_expression(p); /* stops at the keyword 'auf'/'to' */
    ps_expect(p, TK_TO, "'auf' after 'setze'");
    Expr *value = ps_expression(p);
    if (target->kind != EX_IDENT && target->kind != EX_INDEX &&
        target->kind != EX_MEMBER) {
        ps_error_at(p, kw, "'setze' needs a variable, field or element as target");
    }
    Expr *e = ast_expr(EX_ASSIGN, kw->line, kw->col, p->a);
    e->as.assign.op = TK_ASSIGN;
    e->as.assign.target = target;
    e->as.assign.value = value;
    Stmt *s = sexpr(e, kw->line, p->a);
    ps_end_statement(p);
    return s;
}

/* ------------------------------------------------------------------ */
/* verbinde A mit B      ->  bruecke.koppel(A, B)                      */
/* sende   A [mit W]     ->  bruecke.ausloesen(A, W)                   */
/* trenne  A             ->  bruecke.loese(A)                          */
/* ------------------------------------------------------------------ */
Stmt *ps3_bridge(Parser *p) {
    const Token *kw = ps_advance(p);
    Expr *ev = ps_expression(p);
    Expr **args;
    const char *fn;
    int argc;
    if (kw->kind == TK_UNLINK) {
        fn = "loese";
        argc = 1;
        args = arena_alloc(p->a, sizeof(Expr *));
        args[0] = ev;
    } else if (kw->kind == TK_EMIT) {
        fn = "ausloesen";
        if (ps_match(p, TK_WITH)) {
            argc = 2;
            args = arena_alloc(p->a, sizeof(Expr *) * 2);
            args[0] = ev;
            args[1] = ps_expression(p);
        } else {
            argc = 2;
            args = arena_alloc(p->a, sizeof(Expr *) * 2);
            args[0] = ev;
            args[1] = ast_expr(EX_NIL, kw->line, 0, p->a);
        }
    } else {
        fn = "koppel";
        ps_expect(p, TK_WITH, "'mit' after the event name in 'verbinde'");
        argc = 2;
        args = arena_alloc(p->a, sizeof(Expr *) * 2);
        args[0] = ev;
        Expr *target = ps_expression(p);
        if (target->kind == EX_IDENT) {
            /* lazy link: resolve the function only when the event fires,
               so 'verbinde' may appear above the function definition */
            Expr *lam = ast_expr(EX_LAMBDA, kw->line, 0, p->a);
            Param *ps = arena_alloc(p->a, sizeof(Param));
            ps[0] = *ast_param("_wert", NULL, p->a);
            lam->as.lambda.params = ps;
            lam->as.lambda.param_count = 1;
            Expr *call = ast_expr(EX_CALL, kw->line, 0, p->a);
            call->as.call.callee = target;
            Expr **cargs = arena_alloc(p->a, sizeof(Expr *));
            cargs[0] = eident("_wert", kw->line, p->a);
            call->as.call.args = cargs;
            call->as.call.arg_count = 1;
            lam->as.lambda.body = call;
            lam->as.lambda.is_block = false;
            target = lam;
        }
        args[1] = target;
    }
    Expr *call = emodcall("bruecke", fn, args, argc, kw->line, p->a);
    Stmt *s = sexpr(call, kw->line, p->a);
    ps_end_statement(p);
    return s;
}

/* ------------------------------------------------------------------ */
/* wiederhole n mal ... fertig   ->   fuer _wiederhol von 0 bis n-1    */
/* ------------------------------------------------------------------ */
Stmt *ps3_repeat(Parser *p) {
    const Token *kw = ps_advance(p);
    Expr *count = ps_expression(p);
    ps_expect(p, TK_TIMES, "'mal' after the number in 'wiederhole'");
    Stmt *body = ps_body(p);
    Expr *hi = eb(count, TK_MINUS, eint(1, kw->line, p->a), kw->line, p->a);
    Expr *rng = ast_expr(EX_RANGE, kw->line, 0, p->a);
    rng->as.range.lo = eint(0, kw->line, p->a);
    rng->as.range.hi = hi;
    rng->as.range.inclusive = true;
    Stmt *s = ast_stmt(ST_FOR, kw->line, kw->col, p->a);
    s->as.for_s.var = "_wiederhol";
    s->as.for_s.iter = rng;
    s->as.for_s.body = body;
    Decl *d = arena_alloc(p->a, sizeof(Decl));
    memset(d, 0, sizeof(Decl));
    d->kind = DK_VAR;
    d->name = "_wiederhol";
    d->is_const = true;
    s->as.for_s.decl = d;
    return s;
}

/* ------------------------------------------------------------------ */
/* fuer i von 1 bis 20 [schritt s] ... fertig                          */
/* with a fixed integer step this desugars into a plain counted loop   */
/* ------------------------------------------------------------------ */
Stmt *ps3_for_from_to(Parser *p) {
    const Token *kw = ps_advance(p);
    const Token *var = ps_expect(p, TK_IDENT, "loop variable name");
    if (var->kind != TK_IDENT) return ast_stmt(ST_EMPTY, kw->line, kw->col, p->a);
    char *varname = arena_strndup(p->a, var->start, (size_t)var->len);
    ps_expect(p, TK_FROM, "'von' after the loop variable");
    Expr *lo = ps_expression(p);
    ps_expect(p, TK_TO, "'bis' in the loop range");
    Expr *hi = ps_expression(p);

    Expr *step = NULL;
    bool neg = false;
    if (ps_match(p, TK_STEP)) {
        const Token *st = ps_peek(p, 0);
        if (st->kind == TK_MINUS && ps_peek(p, 1)->kind == TK_INT) {
            neg = true;
            ps_advance(p);
            st = ps_peek(p, 0);
        }
        if (st->kind == TK_INT) {
            i64 v = st->int_val;
            if (v == 0) ps_error_at(p, st, "'schritt' cannot be zero");
            step = eint(v, st->line, p->a);
            ps_advance(p);
        } else {
            ps_error_at(p, st, "'schritt' must be a fixed whole number");
            ps_advance(p);
        }
    }

    Stmt *body = ps_body(p);

    if (!step) {
        /* plain ascending range, both ends included */
        Expr *rng = ast_expr(EX_RANGE, kw->line, 0, p->a);
        rng->as.range.lo = lo;
        rng->as.range.hi = hi;
        rng->as.range.inclusive = true;
        Stmt *s = ast_stmt(ST_FOR, kw->line, kw->col, p->a);
        s->as.for_s.var = varname;
        s->as.for_s.iter = rng;
        s->as.for_s.body = body;
        Decl *d = arena_alloc(p->a, sizeof(Decl));
        memset(d, 0, sizeof(Decl));
        d->kind = DK_VAR;
        d->name = varname;
        d->is_const = true;
        s->as.for_s.decl = d;
        return s;
    }

    /* counted loop with step:  fuer k von 0 bis n  { let var = lo + k*s; body } */
    Expr *dist = neg ? eb(lo, TK_MINUS, hi, kw->line, p->a)
                     : eb(hi, TK_MINUS, lo, kw->line, p->a);
    Expr *steps = eb(dist, TK_SLASH, step, kw->line, p->a);
    /* negative steps need no +1: the inclusive range already covers it */
    Expr *rng = ast_expr(EX_RANGE, kw->line, 0, p->a);
    rng->as.range.lo = eint(0, kw->line, p->a);
    rng->as.range.hi = steps;
    rng->as.range.inclusive = true;
    const char *kname = "_zaehler";
    Expr *prod = eb(eident(kname, kw->line, p->a), TK_STAR, step, kw->line, p->a);
    Expr *init = neg ? eb(lo, TK_MINUS, prod, kw->line, p->a)
                     : eb(lo, TK_PLUS, prod, kw->line, p->a);
    Stmt *inner = slet(varname, init, kw->line, p->a);
    /* block: inner let + user body */
    Stmt *combined = ast_stmt(ST_BLOCK, kw->line, kw->col, p->a);
    Stmt **items = arena_alloc(p->a, sizeof(Stmt *) * 2);
    items[0] = inner;
    items[1] = body;
    combined->as.block.stmts = items;
    combined->as.block.count = 2;
    Stmt *s = ast_stmt(ST_FOR, kw->line, kw->col, p->a);
    s->as.for_s.var = kname;
    s->as.for_s.iter = rng;
    s->as.for_s.body = combined;
    Decl *d = arena_alloc(p->a, sizeof(Decl));
    memset(d, 0, sizeof(Decl));
    d->kind = DK_VAR;
    d->name = kname;
    d->is_const = true;
    s->as.for_s.decl = d;
    return s;
}

/* ------------------------------------------------------------------ */
/* waehle x                                                            */
/*   fall 1, 2 dann  ...                                               */
/*   sonst          ...                                                */
/* fertig                                                              */
/*  ->  if-chain over hidden subject variable                          */
/* ------------------------------------------------------------------ */
Stmt *ps3_choose(Parser *p) {
    const Token *kw = ps_advance(p);
    Expr *subject = ps_expression(p);
    const char *subj = "_waehl";
    Stmt *wrapper = ast_stmt(ST_BLOCK, kw->line, kw->col, p->a);
    Stmt **items = NULL;
    int n = 0, cap = 0;

    /* collect arms first, then build the chain from the end backwards */
    typedef struct {
        Expr **pats;
        int np;
        int line;
        Stmt *body;
        bool is_else;
    } Arm;
    Arm arms[128];
    int na = 0;
    bool saw_else = false;
    while (ps_check(p, TK_CASE) || ps_check(p, TK_ELSE)) {
        if (na >= 128) { ps_error_at(p, ps_peek(p, 0), "too many 'fall' arms"); break; }
        Arm *a = &arms[na];
        memset(a, 0, sizeof(*a));
        a->line = ps_peek(p, 0)->line;
        if (ps_match(p, TK_ELSE)) {
            a->is_else = true;
            saw_else = true;
        } else {
            ps_advance(p); /* fall */
            do {
                Expr *pat = ps_expression(p);
                if (a->np == 0) {
                    a->pats = arena_alloc(p->a, sizeof(Expr *));
                } else {
                    Expr **nn = arena_alloc(p->a, sizeof(Expr *) * (size_t)(a->np + 1));
                    memcpy(nn, a->pats, sizeof(Expr *) * (size_t)a->np);
                    a->pats = nn;
                }
                a->pats[a->np++] = pat;
            } while (ps_match(p, TK_COMMA));
            ps_expect(p, TK_THEN, "'dann' after the fall values");
        }
        a->body = ps_arm_body(p);
        na++;
        if (saw_else) break; /* sonst must be last */
    }
    /* close 'waehle': consume its 'fertig' when present. When the last arm
       already consumed the shared 'fertig' (no-arm-fertig style), the end of
       the enclosing block / file is accepted as well. */
    if (!ps_match(p, TK_DONE) && !p->had_error &&
        !ps_check(p, TK_EOF) && !ps_check(p, TK_RBRACE))
        ps_error_at(p, ps_peek(p, 0), "expected 'fertig' to close 'waehle'");

    /* build the chain from the last arm backwards: every earlier arm
       becomes the else of the following one, sonst terminates the chain */
    Stmt *chain = NULL;
    for (int i = na - 1; i >= 0; i--) {
        Arm *a = &arms[i];
        Stmt *st = ast_stmt(ST_IF, a->line, 0, p->a);
        if (a->is_else) {
            st->as.if_s.cond = ast_expr(EX_BOOL, a->line, 0, p->a);
            st->as.if_s.cond->as.bool_lit.v = true;
            st->as.if_s.then_b = a->body;
            st->as.if_s.else_b = NULL;
        } else {
            Expr *cond = NULL;
            for (int j = 0; j < a->np; j++) {
                Expr *eq = eb(eident(subj, a->line, p->a), TK_EQ, a->pats[j], a->line, p->a);
                cond = cond ? el(cond, TK_OROR, eq, a->line, p->a) : eq;
            }
            st->as.if_s.cond = cond;
            st->as.if_s.then_b = a->body;
            st->as.if_s.else_b = chain; /* later arms already nested here */
        }
        chain = st;
    }

    if (n + 2 > cap) {
        cap = n + 2;
        items = xrealloc(items, (size_t)cap * sizeof(Stmt *));
    }
    items[n++] = slet(subj, subject, kw->line, p->a);
    items[n++] = chain ? chain : ast_stmt(ST_EMPTY, kw->line, 0, p->a);
    wrapper->as.block.stmts = items;
    wrapper->as.block.count = n;
    return wrapper;
}
