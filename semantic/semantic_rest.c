/*
 * Farx - Semantic analysis, part 2: statements, function bodies,
 * class/struct checking, quiet return-type inference, the module-level
 * passes (sema_run) and export collection for the module registry.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "semantic_internal.h"

#define tn(t) sm_tn(t)

/* ------------------------------------------------------------------ */
/* Quiet return-type inference (best effort, no diagnostics).          */
/* ------------------------------------------------------------------ */
static SType *infer_body_quiet(Sema *s, Stmt *st) {
    if (!st) return NULL;
    switch (st->kind) {
    case ST_RETURN:
        s->cur_ret_seen = true;
        return st->as.return_s.e ? sm_check_expr(s, st->as.return_s.e) : ty_void();
    case ST_BLOCK:
        for (int i = 0; i < st->as.block.count; i++) {
            SType *r = infer_body_quiet(s, st->as.block.stmts[i]);
            if (r && r->kind != TY_VOID && r->kind != TY_ERROR) return r;
        }
        return NULL;
    case ST_IF: {
        SType *a = infer_body_quiet(s, st->as.if_s.then_b);
        SType *b = st->as.if_s.else_b ? infer_body_quiet(s, st->as.if_s.else_b) : NULL;
        if (a && b && ty_equal(a, b)) return a;
        return a ? a : b;
    }
    case ST_LET: {
        if (st->as.let.init) {
            SType *ty = st->as.let.typ ? sm_resolve_typeexpr(s, st->as.let.typ) : NULL;
            s->expected = ty && ty->kind == TY_FN ? ty : NULL;
            SType *it = sm_check_expr(s, st->as.let.init);
            s->expected = NULL;
            st->as.let.decl->ty = ty ? ty : it;
            sm_scope_declare(s, s->scope, st->as.let.name, st->as.let.decl,
                             st->as.let.decl->ty, st->line);
        }
        return NULL;
    }
    case ST_EXPR:
        sm_check_expr(s, st->as.expr.e);
        return NULL;
    case ST_WHILE:
        sm_check_expr(s, st->as.while_s.cond);
        infer_body_quiet(s, st->as.while_s.body);
        return NULL;
    case ST_FOR:
        sm_check_expr(s, st->as.for_s.iter);
        sm_scope_declare(s, s->scope, st->as.for_s.var, st->as.for_s.decl, ty_any(), st->line);
        infer_body_quiet(s, st->as.for_s.body);
        return NULL;
    default:
        return NULL;
    }
}

SType *sm_infer_fn_ret(Sema *s, FnDecl *fn) {
    int saved = s->errs->len;
    bool was = s->quiet;
    Sema save = *s;
    s->quiet = true;
    s->cur_ret = NULL;
    s->cur_ret_seen = false;
    s->scope = sm_scope_new(s, save.scope);
    if (save.cur_class)
        sm_scope_declare(s, s->scope, "self", NULL, ty_class_in(save.cur_class, s->a), fn->line);
    for (int i = 0; i < fn->param_count; i++) {
        Param *p = &fn->params[i];
        SType *pt = p->typ ? sm_resolve_typeexpr(s, p->typ) : ty_any();
        sm_scope_declare(s, s->scope, p->name, p->decl, pt, fn->line);
    }
    SType *r = infer_body_quiet(s, fn->body);
    while (s->errs->len > saved) free(s->errs->items[--s->errs->len].msg);
    *s = save;
    s->quiet = was;
    if (r && r->kind != TY_ERROR && r->kind != TY_NIL) return r;
    return ty_void();
}

/* ------------------------------------------------------------------ */
/* Blocks.                                                             */
/* ------------------------------------------------------------------ */
SType *sm_block_value(Sema *s, Stmt *block) {
    if (!block) return ty_void();
    if (block->kind != ST_BLOCK) {
        /* a bare expression used as a block */
        if (block->kind == ST_EXPR) return sm_check_expr(s, block->as.expr.e);
        /* any other statement kind (nested if/while/for/...) is checked
           in statement position */
        sm_check_stmt(s, block);
        return ty_void();
    }
    Scope *outer = s->scope;
    s->scope = sm_scope_new(s, outer);
    SType *value = ty_void();
    for (int i = 0; i < block->as.block.count; i++) {
        sm_check_stmt(s, block->as.block.stmts[i]);
        if (block->as.block.stmts[i]->kind == ST_EXPR)
            value = block->as.block.stmts[i]->as.expr.e->ty;
    }
    s->scope = outer;
    return value;
}

/* ------------------------------------------------------------------ */
/* Function body checking.                                             */
/* ------------------------------------------------------------------ */
void sm_check_fn_body(Sema *s, FnDecl *fn, ClassDecl *in_class) {
    Scope *outer = s->scope;
    FnDecl *saved_fn = s->cur_fn;
    ClassDecl *saved_class = s->cur_class;
    StructDecl *saved_struct = s->cur_struct;
    SType *saved_ret = s->cur_ret;
    bool saved_seen = s->cur_ret_seen;
    int saved_loop = s->loop_depth;
    bool saved_init = s->in_init;

    s->scope = sm_scope_new(s, outer);
    s->cur_fn = fn;
    s->cur_class = in_class;
    s->cur_struct = NULL;
    s->loop_depth = 0;
    s->in_init = in_class && strcmp(fn->name, "init") == 0;

    if (in_class)
        sm_scope_declare(s, s->scope, "self", NULL, ty_class_in(in_class, s->a), fn->line);

    for (int i = 0; i < fn->param_count; i++) {
        Param *p = &fn->params[i];
        /* Farx 3.0: untyped parameters are dynamic (Any) - the simple
           way. Typed parameters keep full type checking. */
        SType *pt = p->typ ? sm_resolve_typeexpr(s, p->typ) : ty_any();
        if (!p->decl) {
            p->decl = arena_alloc(s->a, sizeof(Decl));
            memset(p->decl, 0, sizeof(Decl));
            p->decl->kind = DK_PARAM;
            p->decl->name = p->name;
        }
        p->decl->ty = pt;
        p->decl->owner = fn;
        p->decl->is_const = true;
        sm_scope_declare(s, s->scope, p->name, p->decl, pt, fn->line);
    }

    if (fn->ret) {
        s->cur_ret = sm_resolve_typeexpr(s, fn->ret);
    } else {
        s->cur_ret = sm_infer_fn_ret(s, fn);
    }
    s->cur_ret_seen = false;

    if (fn->body && fn->body->kind == ST_BLOCK) {
        Scope *bscope = sm_scope_new(s, s->scope);
        Scope *saved_scope = s->scope;
        s->scope = bscope;
        for (int i = 0; i < fn->body->as.block.count; i++)
            sm_check_stmt(s, fn->body->as.block.stmts[i]);
        s->scope = saved_scope;
    }

    if (s->cur_ret->kind != TY_VOID && !s->cur_ret_seen)
        sm_error(s, fn->line, 0,
                 "function '%s' declares return type '%s' but no path returns a value",
                 fn->name, ty_name(s->cur_ret, s->a));

    s->scope = outer;
    s->cur_fn = saved_fn;
    s->cur_class = saved_class;
    s->cur_struct = saved_struct;
    s->cur_ret = saved_ret;
    s->cur_ret_seen = saved_seen;
    s->loop_depth = saved_loop;
    s->in_init = saved_init;
}

/* ------------------------------------------------------------------ */
/* Class helpers.                                                      */
/* ------------------------------------------------------------------ */
static void collect_self_assigns(Stmt *st, const char **names, int *n) {
    if (!st || *n >= 128) return;
    switch (st->kind) {
    case ST_BLOCK:
        for (int i = 0; i < st->as.block.count; i++)
            collect_self_assigns(st->as.block.stmts[i], names, n);
        break;
    case ST_EXPR: {
        Expr *e = st->as.expr.e;
        /* walk a few expression kinds looking for self.x = ... */
        if (e->kind == EX_ASSIGN && e->as.assign.target->kind == EX_MEMBER &&
            e->as.assign.target->as.member.obj->kind == EX_SELF) {
            if (*n < 128) names[(*n)++] = e->as.assign.target->as.member.name;
        } else if (e->kind == EX_IF) {
            /* rare: assignment inside if-expression block */
            for (int i = 0; i < e->as.if_expr.then_b->as.block.count && e->as.if_expr.then_b->kind == ST_BLOCK; i++)
                collect_self_assigns(e->as.if_expr.then_b->as.block.stmts[i], names, n);
            if (e->as.if_expr.else_b && e->as.if_expr.else_b->kind == ST_BLOCK)
                for (int i = 0; i < e->as.if_expr.else_b->as.block.count; i++)
                    collect_self_assigns(e->as.if_expr.else_b->as.block.stmts[i], names, n);
        }
        break;
    }
    case ST_IF:
        collect_self_assigns(st->as.if_s.then_b, names, n);
        collect_self_assigns(st->as.if_s.else_b, names, n);
        break;
    case ST_WHILE:
        collect_self_assigns(st->as.while_s.body, names, n);
        break;
    case ST_LOOP:
        collect_self_assigns(st->as.loop_s.body, names, n);
        break;
    case ST_FOR:
        collect_self_assigns(st->as.for_s.body, names, n);
        break;
    case ST_TRY:
        collect_self_assigns(st->as.try_s.body, names, n);
        for (int i = 0; i < st->as.try_s.catch_count; i++)
            collect_self_assigns(st->as.try_s.catches[i].block, names, n);
        collect_self_assigns(st->as.try_s.finally_b, names, n);
        break;
    default:
        break;
    }
}

static void check_class(Sema *s, ClassDecl *c) {
    Scope *saved_scope = s->scope;
    s->scope = s->module_scope;

    for (int i = 0; i < c->field_count; i++) {
        FieldDecl *f = &c->fields[i];
        SType *ty;
        if (f->typ) {
            ty = sm_resolve_typeexpr(s, f->typ);
        } else if (f->default_expr) {
            s->expected = NULL;
            ty = sm_check_expr(s, f->default_expr);
        } else {
            /* Farx 3.0: fields without type/default are dynamic (Any) */
            f->decl->ty = ty_any();
            ty = ty_error();
        }
        if (f->default_expr && ty->kind != TY_ERROR) {
            SType *dt = sm_check_expr(s, f->default_expr);
            if (!ty_assignable(ty, dt))
                sm_error(s, f->line, 0, "default for field '%s': expected '%s', found '%s'",
                         f->name, tn(ty), tn(dt));
        }
        f->decl->ty = ty;
        f->decl->owner = c;
    }

    FnDecl *init = NULL;
    for (int i = 0; i < c->method_count; i++)
        if (strcmp(c->methods[i]->name, "init") == 0) init = c->methods[i];

    bool needs_init = false;
    for (int i = 0; i < c->field_count; i++)
        if (!c->fields[i].default_expr) needs_init = true;
    if (needs_init && !init && !c->resolved_super)
        sm_error(s, c->line, 0,
                 "class '%s' has fields without defaults: add an init() method "
                 "that assigns them, or give each field a default value", c->name);

    const char *assigned[128];
    int na = 0;
    if (init) collect_self_assigns(init->body, assigned, &na);
    for (int i = 0; i < c->field_count; i++) {
        if (c->fields[i].default_expr) continue;
        bool ok = false;
        for (int k = 0; k < na; k++)
            if (strcmp(assigned[k], c->fields[i].name) == 0) { ok = true; break; }
        if (!ok && init && !c->resolved_super)
            sm_error(s, init->line, 0,
                     "init() does not assign field '%s' of class '%s'",
                     c->fields[i].name, c->name);
    }

    for (int i = 0; i < c->method_count; i++)
        sm_check_fn_body(s, c->methods[i], c);

    s->scope = saved_scope;
}

static void check_struct(Sema *s, StructDecl *st) {
    Scope *saved_scope = s->scope;
    s->scope = s->module_scope;
    for (int i = 0; i < st->field_count; i++) {
        FieldDecl *f = &st->fields[i];
        SType *ty;
        if (f->typ) ty = sm_resolve_typeexpr(s, f->typ);
        else if (f->default_expr) ty = sm_check_expr(s, f->default_expr);
        else {
            /* Farx 3.0: fields without type/default are dynamic (Any) */
            f->decl->ty = ty_any();
            ty = ty_error();
        }
        if (f->default_expr && ty->kind != TY_ERROR) {
            SType *dt = sm_check_expr(s, f->default_expr);
            if (!ty_assignable(ty, dt))
                sm_error(s, f->line, 0, "default for field '%s': expected '%s', found '%s'",
                         f->name, tn(ty), tn(dt));
        }
        f->decl->ty = ty;
        f->decl->owner = st;
    }
    s->scope = saved_scope;
}

/* ------------------------------------------------------------------ */
/* Statements.                                                         */
/* ------------------------------------------------------------------ */
void sm_check_stmt(Sema *s, Stmt *st) {
    switch (st->kind) {
    case ST_LET: {
        if (!st->as.let.init) {
            sm_error(s, st->line, 0, "variable '%s' needs an initializer", st->as.let.name);
            return;
        }
        SType *ann = st->as.let.typ ? sm_resolve_typeexpr(s, st->as.let.typ) : NULL;
        bool lam = st->as.let.init->kind == EX_LAMBDA && ann && ann->kind == TY_FN;
        if (lam) s->expected = ann;
        SType *it = sm_check_expr(s, st->as.let.init);
        s->expected = NULL;
        SType *ty = ann ? ann : it;
        if (ann && !ty_assignable(ann, it) && !s->quiet)
            sm_error(s, st->line, 0, "cannot initialize '%s' (type '%s') with '%s'",
                     st->as.let.name, tn(ann), tn(it));
        Decl *d = st->as.let.decl;
        d->ty = ty;
        d->is_const = st->as.let.is_const;
        d->owner = s->cur_fn; /* NULL at module level => global */
        sm_scope_declare(s, s->scope, st->as.let.name, d, ty, st->line);
        break;
    }
    case ST_EXPR:
        sm_check_expr(s, st->as.expr.e);
        break;
    case ST_BLOCK:
        sm_block_value(s, st);
        break;
    case ST_IF: {
        SType *c = sm_check_expr(s, st->as.if_s.cond);
        /* Farx 3.0: dynamic (Any) conditions are allowed */
        if (c->kind != TY_BOOL && c->kind != TY_ERROR && c->kind != TY_ANY && c->kind != TY_VAR)
            sm_error(s, st->line, 0, "'if' condition must be Bool, found '%s'", tn(c));
        sm_block_value(s, st->as.if_s.then_b);
        if (st->as.if_s.else_b) sm_block_value(s, st->as.if_s.else_b);
        break;
    }
    case ST_WHILE: {
        SType *c = sm_check_expr(s, st->as.while_s.cond);
        if (c->kind != TY_BOOL && c->kind != TY_ERROR)
            sm_error(s, st->line, 0, "'while' condition must be Bool, found '%s'", tn(c));
        s->loop_depth++;
        sm_block_value(s, st->as.while_s.body);
        s->loop_depth--;
        break;
    }
    case ST_LOOP:
        s->loop_depth++;
        sm_block_value(s, st->as.loop_s.body);
        s->loop_depth--;
        break;
    case ST_FOR: {
        SType *it = sm_check_expr(s, st->as.for_s.iter);
        SType *var_ty;
        if (it->kind == TY_ARRAY) var_ty = it->elem;
        else if (it->kind == TY_RANGE) var_ty = ty_int();
        else if (it->kind == TY_STRING) var_ty = ty_string();
        else if (it->kind == TY_ERROR) var_ty = ty_error();
        else if (it->kind == TY_ANY || it->kind == TY_VAR) var_ty = ty_any(); /* dynamic */
        else {
            sm_error(s, st->line, 0,
                     "cannot iterate over '%s'; expected Array, Range or String "
                     "(for maps use .keys() or .values())", tn(it));
            var_ty = ty_error();
        }
        Decl *d = st->as.for_s.decl;
        d->ty = var_ty;
        d->owner = s->cur_fn;
        d->is_const = true;
        s->loop_depth++;
        Scope *outer = s->scope;
        s->scope = sm_scope_new(s, outer);
        sm_scope_declare(s, s->scope, st->as.for_s.var, d, var_ty, st->line);
        sm_block_value(s, st->as.for_s.body);
        s->scope = outer;
        s->loop_depth--;
        break;
    }
    case ST_BREAK:
    case ST_CONTINUE:
        if (s->loop_depth == 0)
            sm_error(s, st->line, 0, "'%s' outside of a loop",
                     st->kind == ST_BREAK ? "break" : "continue");
        break;
    case ST_RETURN: {
        if (!s->cur_fn) {
            sm_error(s, st->line, 0, "'return' outside of a function");
            return;
        }
        s->cur_ret_seen = true;
        if (st->as.return_s.e) {
            /* a lambda returned from a function whose declared return
               type is a Fn type inherits that signature */
            bool lam = st->as.return_s.e->kind == EX_LAMBDA &&
                       s->cur_ret && s->cur_ret->kind == TY_FN;
            if (lam) s->expected = s->cur_ret;
            SType *t = sm_check_expr(s, st->as.return_s.e);
            s->expected = NULL;
            if (!s->cur_ret) {
                /* unannotated: first return defines the type */
                s->cur_ret = t;
            } else if (!ty_assignable(s->cur_ret, t)) {
                sm_error(s, st->line, 0, "return type mismatch: expected '%s', found '%s'",
                         tn(s->cur_ret), tn(t));
            }
        } else if (s->cur_ret && s->cur_ret->kind != TY_VOID && s->cur_ret->kind != TY_ERROR) {
            sm_error(s, st->line, 0, "function '%s' must return a value of type '%s'",
                     s->cur_fn->name, tn(s->cur_ret));
        }
        break;
    }
    case ST_THROW:
        sm_check_expr(s, st->as.throw_s.e);
        break;
    case ST_TRY: {
        sm_block_value(s, st->as.try_s.body);
        for (int i = 0; i < st->as.try_s.catch_count; i++) {
            CatchClause *cc = &st->as.try_s.catches[i];
            Scope *outer = s->scope;
            s->scope = sm_scope_new(s, outer);
            SType *ct = ty_any();
            if (cc->typ) {
                ct = sm_resolve_typeexpr(s, cc->typ);
                if (ct->kind != TY_CLASS && ct->kind != TY_ERROR)
                    sm_error(s, cc->line, 0,
                             "catch type must be an Error class, found '%s'", tn(ct));
            }
            if (cc->var) {
                Decl *d = arena_alloc(s->a, sizeof(Decl));
                memset(d, 0, sizeof(Decl));
                d->kind = DK_VAR;
                d->name = cc->var;
                d->ty = ct;
                d->owner = s->cur_fn;
                cc->decl = d;
                sm_scope_declare(s, s->scope, cc->var, d, ct, cc->line);
            }
            sm_block_value(s, cc->block);
            s->scope = outer;
        }
        if (st->as.try_s.finally_b) sm_block_value(s, st->as.try_s.finally_b);
        break;
    }
    case ST_FN: {
        FnDecl *fn = st->as.fn_s.fn;
        if (!fn->decl) {
            fn->decl = arena_alloc(s->a, sizeof(Decl));
            memset(fn->decl, 0, sizeof(Decl));
            fn->decl->kind = DK_FN;
            fn->decl->name = fn->name;
            fn->decl->is_async = fn->is_async;
        }
        fn->decl->owner = fn;
        /* nested function signature */
        SType **params = arena_alloc(s->a, sizeof(SType *) * (size_t)(fn->param_count ? fn->param_count : 1));
        for (int i = 0; i < fn->param_count; i++) {
            /* Farx 3.0: untyped parameters are dynamic (Any) */
            params[i] = fn->params[i].typ ? sm_resolve_typeexpr(s, fn->params[i].typ) : ty_any();
        }
        SType *ret = fn->ret ? sm_resolve_typeexpr(s, fn->ret) : sm_infer_fn_ret(s, fn);
        SType *ft = ty_fn(params, fn->param_count, ret, fn->is_async, s->a);
        fn->decl->ty = ft;
        sm_scope_declare(s, s->scope, fn->name, fn->decl, ft, fn->line);
        sm_check_fn_body(s, fn, NULL);
        break;
    }
    case ST_CLASS:
    case ST_STRUCT:
        sm_error(s, st->line, 0, "%s declarations must be at module top level",
                 st->kind == ST_CLASS ? "class" : "struct");
        break;
    case ST_IMPORT:
        /* handled by the module pass; ignore here */
        break;
    case ST_EMPTY:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Module-level passes.                                                */
/* ------------------------------------------------------------------ */
static void declare_builtins(Sema *s) {
    struct { const char *name; const char *sig; } fns[] = {
        {"print", "()->Void"},     /* variadic; special-cased at calls */
        {"druck", "()->Void"},     /* German twins of print */
        {"drucke", "()->Void"},
        {"sag", "()->Void"},
        {"sage", "()->Void"},      /* Farx 3.0: sage / say */
        {"say", "()->Void"},
        {"str", "(Any)->String"},
        {"text", "(Any)->String"},
        {"int", "(Any)->Int"},
        {"zahl", "(Any)->Int"},
        {"float", "(Any)->Float"},
        {"kommazahl", "(Any)->Float"},
        {"len", "(Any)->Int"},
        {"laenge", "(Any)->Int"},
        {"type_of", "(Any)->String"},
        {"typ_von", "(Any)->String"},
        {"typ", "(Any)->String"},
        {"assert", "()->Void"},    /* 1-2 args; special-cased */
        {"pruefe", "()->Void"},
        {"panic", "(String)->Void"},
        {"panik", "(String)->Void"},
        {"spawn", "(Any)->Any"},   /* special-cased at calls */
        {"starte", "(Any)->Any"},
        {"exportiere", "(Any, Any)->Void"}, /* queue an export request */
        {"input", "(Any)->String"},  /* one line from stdin; optional prompt */
        {"ask", "(Any)->String"},
        {"eingabe", "(Any)->String"},
        {"frage", "(Any)->String"},
        {NULL, NULL}
    };
    for (int i = 0; fns[i].name; i++) {
        Decl *d = arena_alloc(s->a, sizeof(Decl));
        memset(d, 0, sizeof(Decl));
        d->kind = DK_BUILTIN;
        d->name = fns[i].name;
        SType *ty = strcmp(fns[i].name, "print") == 0 || strcmp(fns[i].name, "assert") == 0
                        ? ty_fn(NULL, 0, ty_void(), false, s->a)
                        : sm_sig_to_fn_pub(fns[i].sig, false, s->a);
        sm_scope_declare(s, s->module_scope, fns[i].name, d, ty, 0);
    }
}

bool sema_run(Program *prog, SemaModule *modules, Arena *a, Errors *errs) {
    ty_set_cache_arena(a);
    sm_tn_scratch = a;

    Sema s;
    memset(&s, 0, sizeof(s));
    s.a = a;
    s.errs = errs;
    s.file = prog->file;
    s.modules = modules;
    s.module_scope = sm_scope_new(&s, NULL);
    s.scope = s.module_scope;

    declare_builtins(&s);

    /* pass 1a: imports and type declarations */
    for (int i = 0; i < prog->count; i++) {
        Stmt *st = prog->items[i];
        if (st->kind == ST_IMPORT) {
            const char *name = st->as.import.module;
            SemaModule *mod = NULL;
            for (SemaModule *m = s.modules; m; m = m->next)
                if (strcmp(m->name, name) == 0) { mod = m; break; }
            if (!mod) {
                mod = sema_native_module(name, a);
                if (mod) {
                    mod->next = s.modules;
                    s.modules = mod;
                }
            }
            if (!mod) {
                sm_error(&s, st->line, 0, "unknown module '%s' (not found in project, stdlib or native modules)", name);
                continue;
            }
            if (st->as.import.from_style) {
                for (int k = 0; k < st->as.import.name_count; k++) {
                    const char *nm = st->as.import.names[k];
                    SemaSymbol *x = NULL;
                    bool found = false;
                    for (SemaSymbol *e2 = mod->exports; e2; e2 = e2->next)
                        if (strcmp(e2->name, nm) == 0) { x = e2; found = true; break; }
                    if (!found) {
                        sm_error(&s, st->line, 0, "module '%s' has no export '%s'", name, nm);
                        continue;
                    }
                    Decl *d = arena_alloc(a, sizeof(Decl));
                    memset(d, 0, sizeof(Decl));
                    d->kind = x->kind == DK_FN ? DK_FN : (x->kind == DK_CLASS ? DK_CLASS : DK_VAR);
                    d->name = nm;
                    d->owner = x->decl;
                    DeclKind k2 = x->kind;
                    if (k2 == DK_FN || k2 == DK_CLASS || k2 == DK_STRUCT) d->owner = x->decl;
                    sm_scope_declare(&s, s.module_scope, nm, d, x->ty, st->line);
                }
            } else {
                Decl *d = arena_alloc(a, sizeof(Decl));
                memset(d, 0, sizeof(Decl));
                d->kind = DK_BUILTIN;
                d->name = name;
                Symbol *sym = sm_scope_declare(&s, s.module_scope, name, d, ty_module(), st->line);
                sym->is_module_ns = true;
                sym->module = mod;
            }
        } else if (st->kind == ST_CLASS) {
            ClassDecl *c = st->as.class_s.cls;
            if (!c->decl) {
                c->decl = arena_alloc(a, sizeof(Decl));
                memset(c->decl, 0, sizeof(Decl));
                c->decl->kind = DK_CLASS;
                c->decl->name = c->name;
            }
            c->decl->owner = c;
            c->decl->ty = ty_class_in(c, a);
            sm_scope_declare(&s, s.module_scope, c->name, c->decl, c->decl->ty, st->line);
        } else if (st->kind == ST_STRUCT) {
            StructDecl *st2 = st->as.struct_s.st;
            if (!st2->decl) {
                st2->decl = arena_alloc(a, sizeof(Decl));
                memset(st2->decl, 0, sizeof(Decl));
                st2->decl->kind = DK_STRUCT;
                st2->decl->name = st2->name;
            }
            st2->decl->owner = st2;
            st2->decl->ty = ty_struct_in(st2, a);
            sm_scope_declare(&s, s.module_scope, st2->name, st2->decl, st2->decl->ty, st->line);
        }
    }

    /* pass 1b: module function signatures (classes are now known) */
    for (int i = 0; i < prog->count; i++) {
        Stmt *st = prog->items[i];
        if (st->kind != ST_FN) continue;
        FnDecl *fn = st->as.fn_s.fn;
        if (!fn->decl) {
            fn->decl = arena_alloc(a, sizeof(Decl));
            memset(fn->decl, 0, sizeof(Decl));
            fn->decl->kind = DK_FN;
            fn->decl->name = fn->name;
            fn->decl->is_async = fn->is_async;
        }
        fn->decl->owner = fn;
        s.cur_fn = fn; /* generic parameters are visible during signature resolution */
        SType **params = arena_alloc(a, sizeof(SType *) * (size_t)(fn->param_count ? fn->param_count : 1));
        for (int k = 0; k < fn->param_count; k++) {
            /* Farx 3.0: untyped parameters are dynamic (Any) */
            params[k] = fn->params[k].typ ? sm_resolve_typeexpr(&s, fn->params[k].typ) : ty_any();
        }
        SType *ret;
        if (fn->ret) ret = sm_resolve_typeexpr(&s, fn->ret);
        else ret = sm_infer_fn_ret(&s, fn);
        s.cur_fn = NULL;
        SType *ft = ty_fn(params, fn->param_count, ret, fn->is_async, a);
        fn->decl->ty = ft;
        sm_scope_declare(&s, s.module_scope, fn->name, fn->decl, ft, fn->line);
    }

    /* pass 2: bodies, class internals, globals and top-level statements */
    for (int i = 0; i < prog->count; i++) {
        Stmt *st = prog->items[i];
        switch (st->kind) {
        case ST_FN:
            sm_check_fn_body(&s, st->as.fn_s.fn, NULL);
            break;
        case ST_CLASS: {
            ClassDecl *c = st->as.class_s.cls;
            if (c->super_name) {
                Symbol *sup = sm_scope_lookup(&s, c->super_name);
                if (!sup || !sup->decl || sup->decl->kind != DK_CLASS) {
                    sm_error(&s, st->line, 0, "unknown super class '%s'", c->super_name);
                } else {
                    c->resolved_super = (ClassDecl *)sup->decl->owner;
                    ClassDecl *cur = c->resolved_super;
                    int hops = 0;
                    while (cur && hops++ < 64) {
                        if (cur == c) {
                            sm_error(&s, st->line, 0, "inheritance cycle involving class '%s'", c->name);
                            c->resolved_super = NULL;
                            break;
                        }
                        cur = cur->resolved_super;
                    }
                }
            }
            check_class(&s, c);
            break;
        }
        case ST_STRUCT:
            check_struct(&s, st->as.struct_s.st);
            break;
        case ST_LET:
            sm_check_stmt(&s, st); /* declares into module_scope (s.scope == module_scope) */
            break;
        case ST_IMPORT:
            break;
        default:
            sm_check_stmt(&s, st);
            break;
        }
    }

    return errs->len == 0;
}

SemaModule *sema_collect_exports(Program *prog, const char *name, Arena *a) {
    SemaModule *m = arena_alloc(a, sizeof(SemaModule));
    memset(m, 0, sizeof(SemaModule));
    m->name = arena_strdup(a, name);
    SemaSymbol *head = NULL;
    for (int i = 0; i < prog->count; i++) {
        Stmt *st = prog->items[i];
        if (st->kind == ST_FN && !st->as.fn_s.fn->is_private) {
            FnDecl *fn = st->as.fn_s.fn;
            SemaSymbol *x = arena_alloc(a, sizeof(SemaSymbol));
            x->name = fn->name;
            x->ty = fn->decl ? fn->decl->ty : ty_any();
            x->kind = DK_FN;
            x->is_async = fn->is_async;
            x->decl = fn;
            x->next = head;
            head = x;
        } else if (st->kind == ST_CLASS && !st->as.class_s.cls->is_private) {
            ClassDecl *c = st->as.class_s.cls;
            SemaSymbol *x = arena_alloc(a, sizeof(SemaSymbol));
            x->name = c->name;
            x->ty = c->decl ? c->decl->ty : ty_any();
            x->kind = DK_CLASS;
            x->decl = c;
            x->next = head;
            head = x;
        } else if (st->kind == ST_STRUCT && !st->as.struct_s.st->is_private) {
            StructDecl *st2 = st->as.struct_s.st;
            SemaSymbol *x = arena_alloc(a, sizeof(SemaSymbol));
            x->name = st2->name;
            x->ty = st2->decl ? st2->decl->ty : ty_any();
            x->kind = DK_STRUCT;
            x->decl = st2;
            x->next = head;
            head = x;
        } else if (st->kind == ST_LET && !st->as.let.decl->is_private) {
            SemaSymbol *x = arena_alloc(a, sizeof(SemaSymbol));
            x->name = st->as.let.name;
            x->ty = st->as.let.decl->ty ? st->as.let.decl->ty : ty_any();
            x->kind = DK_VAR;
            x->decl = st->as.let.decl;
            x->next = head;
            head = x;
        }
    }
    m->exports = head;
    return m;
}
