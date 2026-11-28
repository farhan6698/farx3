/*
 * Farx - Semantic analysis, part 1: scopes, built-in methods,
 * call checking with generics, and expression typing.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "semantic_internal.h"
#include "method_alias.h"
#include <stdarg.h>

/* ------------------------------------------------------------------ */
/* Diagnostics.                                                        */
/* ------------------------------------------------------------------ */
void sm_error(Sema *s, int line, int col, const char *fmt, ...) {
    if (s->quiet) return;
    va_list ap; va_start(ap, fmt);
    StrBuf sb; sb_init(&sb); sb_vprintf(&sb, fmt, ap); va_end(ap);
    err_add(s->errs, s->file, line, col, "%s", sb.data ? sb.data : "");
    sb_free(&sb);
}

Arena *sm_tn_scratch = NULL;
const char *sm_tn(const SType *t) { return ty_name(t, sm_tn_scratch); }
#define tn(t) sm_tn(t)

/* ------------------------------------------------------------------ */
/* Scopes.                                                             */
/* ------------------------------------------------------------------ */
Scope *sm_scope_new(Sema *s, Scope *parent) {
    Scope *sc = arena_alloc(s->a, sizeof(Scope));
    sc->parent = parent;
    sc->head = NULL;
    sc->depth = parent ? parent->depth + 1 : 0;
    return sc;
}

Symbol *sm_scope_declare(Sema *s, Scope *sc, const char *name, Decl *d, SType *ty, int line) {
    for (Symbol *x = sc->head; x; x = x->next) {
        if (strcmp(x->name, name) == 0) {
            sm_error(s, line, 0, "duplicate declaration of '%s' in the same scope", name);
            return x;
        }
    }
    Symbol *sym = arena_alloc(s->a, sizeof(Symbol));
    sym->name = name;
    sym->decl = d;
    sym->ty = ty;
    sym->is_module_ns = false;
    sym->next = sc->head;
    sc->head = sym;
    if (d) d->depth = sc->depth;
    return sym;
}

Symbol *sm_scope_lookup(Sema *s, const char *name) {
    for (Scope *sc = s->scope; sc; sc = sc->parent)
        for (Symbol *x = sc->head; x; x = x->next)
            if (strcmp(x->name, name) == 0) return x;
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Type expression resolution.                                         */
/* ------------------------------------------------------------------ */
SType *sm_resolve_typeexpr(Sema *s, TypeExpr *t) {
    if (!t) return ty_void();
    if (t->kind == TX_FN) {
        SType **params = arena_alloc(s->a, sizeof(SType *) * (size_t)(t->param_count ? t->param_count : 1));
        for (int i = 0; i < t->param_count; i++) params[i] = sm_resolve_typeexpr(s, t->params[i]);
        SType *ret = t->ret ? sm_resolve_typeexpr(s, t->ret) : ty_void();
        return ty_fn(params, t->param_count, ret, false, s->a);
    }
    const char *n = t->name;
    /* Farx 2.0: bilingual builtin types (EN / DE) */
    if (strcmp(n, "Int") == 0 || strcmp(n, "Zahl") == 0) return ty_int();
    if (strcmp(n, "Float") == 0 || strcmp(n, "Kommazahl") == 0) return ty_float();
    if (strcmp(n, "String") == 0 || strcmp(n, "Text") == 0) return ty_string();
    if (strcmp(n, "Bool") == 0 || strcmp(n, "Logik") == 0) return ty_bool();
    if (strcmp(n, "Void") == 0 || strcmp(n, "Nichts") == 0) return ty_void();
    if (strcmp(n, "Any") == 0 || strcmp(n, "Beliebig") == 0) return ty_any();
    if (strcmp(n, "Range") == 0 || strcmp(n, "Bereich") == 0) return ty_range(s->a);
    const char *gen_kind = NULL; /* Array / Map / Future canonical name */
    if (strcmp(n, "Array") == 0 || strcmp(n, "Liste") == 0) gen_kind = "Array";
    else if (strcmp(n, "Map") == 0 || strcmp(n, "Abbild") == 0) gen_kind = "Map";
    else if (strcmp(n, "Future") == 0 || strcmp(n, "Zukunft") == 0) gen_kind = "Future";
    if (gen_kind) {
        if (t->gen_count == 0) {
            sm_error(s, t->line, 0, "type '%s' requires type arguments, e.g. '%s<%s>'", n, n,
                     strcmp(gen_kind, "Map") == 0 ? "String, Int" : "Int");
            return ty_error();
        }
        SType **gs = arena_alloc(s->a, sizeof(SType *) * (size_t)t->gen_count);
        for (int i = 0; i < t->gen_count; i++) gs[i] = sm_resolve_typeexpr(s, t->gen[i]);
        if (strcmp(gen_kind, "Array") == 0) return ty_array(gs[0], s->a);
        if (strcmp(gen_kind, "Future") == 0) return ty_future(gs[0], s->a);
        if (t->gen_count != 2) {
            sm_error(s, t->line, 0, "Map takes exactly two type arguments: Map<K, V>");
            return ty_error();
        }
        return ty_map(gs[0], gs[1], s->a);
    }
    /* generic parameter of the current function? */
    if (s->cur_fn && s->cur_fn->generic_count) {
        for (int i = 0; i < s->cur_fn->generic_count; i++)
            if (strcmp(s->cur_fn->generics[i], n) == 0) return ty_var(n);
    }
    /* class or struct in module scope (or current scope chain) */
    for (Scope *sc = s->scope; sc; sc = sc->parent)
        for (Symbol *x = sc->head; x; x = x->next)
            if (strcmp(x->name, n) == 0 && x->ty &&
                (x->ty->kind == TY_CLASS || x->ty->kind == TY_STRUCT))
                return x->ty;
    sm_error(s, t->line, 0, "unknown type '%s'", n);
    return ty_error();
}

/* ------------------------------------------------------------------ */
/* Generics substitution.                                              */
/* ------------------------------------------------------------------ */
typedef struct { const char *name; SType *bound; } GenBind;

static SType *subst_type(SType *t, GenBind *binds, int nbinds, Arena *a) {
    if (!t) return t;
    if (t->kind == TY_VAR) {
        for (int i = 0; i < nbinds; i++)
            if (strcmp(binds[i].name, t->generic_name) == 0) return binds[i].bound;
        return t;
    }
    if (t->kind == TY_ARRAY) return ty_array(subst_type(t->elem, binds, nbinds, a), a);
    if (t->kind == TY_MAP) return ty_map(subst_type(t->key, binds, nbinds, a),
                                         subst_type(t->elem, binds, nbinds, a), a);
    if (t->kind == TY_FUTURE) return ty_future(subst_type(t->elem, binds, nbinds, a), a);
    if (t->kind == TY_FN) {
        SType **ps = arena_alloc(a, sizeof(SType *) * (size_t)(t->param_count ? t->param_count : 1));
        for (int i = 0; i < t->param_count; i++) ps[i] = subst_type(t->params[i], binds, nbinds, a);
        return ty_fn(ps, t->param_count, subst_type(t->elem, binds, nbinds, a), t->is_async, a);
    }
    return t;
}

static bool type_contains_any_var(SType *t) {
    if (!t) return false;
    if (t->kind == TY_VAR) return true;
    if (t->kind == TY_ARRAY) return type_contains_any_var(t->elem);
    if (t->kind == TY_MAP) return type_contains_any_var(t->key) || type_contains_any_var(t->elem);
    if (t->kind == TY_FUTURE) return type_contains_any_var(t->elem);
    if (t->kind == TY_FN) {
        for (int i = 0; i < t->param_count; i++)
            if (type_contains_any_var(t->params[i])) return true;
        return type_contains_any_var(t->elem);
    }
    return false;
}

static bool type_contains_var(SType *t, const char *name) {
    if (!t) return false;
    if (t->kind == TY_VAR) return strcmp(t->generic_name, name) == 0;
    if (t->kind == TY_ARRAY) return type_contains_var(t->elem, name);
    if (t->kind == TY_MAP) return type_contains_var(t->key, name) || type_contains_var(t->elem, name);
    if (t->kind == TY_FUTURE) return type_contains_var(t->elem, name);
    if (t->kind == TY_FN) {
        for (int i = 0; i < t->param_count; i++)
            if (type_contains_var(t->params[i], name)) return true;
        return type_contains_var(t->elem, name);
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Operator rules.                                                     */
/* ------------------------------------------------------------------ */
static bool is_numeric(SType *t) { return t->kind == TY_INT || t->kind == TY_FLOAT; }

SType *sm_binary_result(Sema *s, TokenKind op, SType *l, SType *r) {
    /* Farx 3.0: Any is the dynamic escape hatch - every operator works */
    bool dyn = l->kind == TY_ANY || r->kind == TY_ANY;
    switch (op) {
    case TK_EQ: case TK_NEQ: case TK_LT: case TK_GT: case TK_LTE: case TK_GTE:
    case TK_ANDAND: case TK_OROR:
        return ty_bool();
    case TK_PLUS:
        if (l->kind == TY_STRING && r->kind == TY_STRING) return ty_string();
        if (l->kind == TY_ARRAY && r->kind == TY_ARRAY && ty_equal(l, r)) return l;
        if (dyn) return ty_any();
        if (l->kind == TY_VAR || r->kind == TY_VAR) return l;
        goto arith;
    case TK_MINUS: case TK_STAR: case TK_SLASH: case TK_PERCENT: case TK_POW:
    arith:
        if (dyn) return ty_any();
        if (l->kind == TY_VAR || r->kind == TY_VAR) return l->kind == TY_VAR ? l : r;
        if (is_numeric(l) && is_numeric(r)) {
            if (op == TK_PERCENT) return l->kind == TY_INT && r->kind == TY_INT ? ty_int() : ty_error();
            if (op == TK_POW) return l->kind == TY_INT && r->kind == TY_INT ? ty_int() : ty_float();
            if (l->kind == TY_FLOAT || r->kind == TY_FLOAT) return ty_float();
            return ty_int();
        }
        return ty_error();
    case TK_AMP: case TK_PIPE: case TK_CARET: case TK_SHL: case TK_SHR:
        if (dyn) return ty_any();
        if (l->kind == TY_INT && r->kind == TY_INT) return ty_int();
        if (l->kind == TY_VAR || r->kind == TY_VAR) return l;
        return ty_error();
    case TK_DOTDOT: case TK_DOTDOTEQ:
        return ty_range(s->a);
    default:
        return ty_error();
    }
}

/* ------------------------------------------------------------------ */
/* Built-in methods on Array / String / Map / Range.                   */
/* ------------------------------------------------------------------ */
typedef struct { SType *ret; SType **params; int param_count; } MethodSig;

static bool builtin_method(Sema *s, SType *recv, const char *name, MethodSig *out) {
    out->params = NULL;
    out->param_count = 0;
    out->ret = NULL;
    Arena *SA = s->a;
    /* German method spellings resolve to the canonical English name */
    name = fx_canon_method(name);

#define PARAMS2(p0, p1)                                                 \
    do {                                                                \
        out->params = arena_alloc(SA, sizeof(SType *) * 2);             \
        out->params[0] = (p0); out->params[1] = (p1);                   \
        out->param_count = 2;                                           \
    } while (0)
#define PARAMS1(p0)                                                     \
    do {                                                                \
        out->params = arena_alloc(SA, sizeof(SType *) * 1);             \
        out->params[0] = (p0);                                          \
        out->param_count = 1;                                           \
    } while (0)

    if (recv->kind == TY_ARRAY) {
        SType *T = recv->elem;
        if (strcmp(name, "len") == 0) out->ret = ty_int();
        else if (strcmp(name, "is_empty") == 0) out->ret = ty_bool();
        else if (strcmp(name, "push") == 0) { out->ret = ty_void(); PARAMS1(T); }
        else if (strcmp(name, "pop") == 0) out->ret = T;
        else if (strcmp(name, "insert") == 0) { out->ret = ty_void(); PARAMS2(ty_int(), T); }
        else if (strcmp(name, "remove_at") == 0) { out->ret = T; PARAMS1(ty_int()); }
        else if (strcmp(name, "index_of") == 0) { out->ret = ty_int(); PARAMS1(T); }
        else if (strcmp(name, "contains") == 0) { out->ret = ty_bool(); PARAMS1(T); }
        else if (strcmp(name, "join") == 0) { out->ret = ty_string(); PARAMS1(ty_string()); }
        else if (strcmp(name, "slice") == 0) { out->ret = recv; PARAMS2(ty_int(), ty_int()); }
        else if (strcmp(name, "reverse") == 0) out->ret = recv;
        else if (strcmp(name, "sort") == 0) out->ret = ty_void();
        else if (strcmp(name, "clear") == 0) out->ret = ty_void();
        else if (strcmp(name, "first") == 0) out->ret = T;
        else if (strcmp(name, "last") == 0) out->ret = T;
        else if (strcmp(name, "clone") == 0) out->ret = recv;
        else return false;
        return true;
    }
    if (recv->kind == TY_STRING) {
        if (strcmp(name, "len") == 0) out->ret = ty_int();
        else if (strcmp(name, "is_empty") == 0) out->ret = ty_bool();
        else if (strcmp(name, "upper") == 0) out->ret = ty_string();
        else if (strcmp(name, "lower") == 0) out->ret = ty_string();
        else if (strcmp(name, "trim") == 0) out->ret = ty_string();
        else if (strcmp(name, "split") == 0) { out->ret = ty_array(ty_string(), s->a); PARAMS1(ty_string()); }
        else if (strcmp(name, "contains") == 0) { out->ret = ty_bool(); PARAMS1(ty_string()); }
        else if (strcmp(name, "starts_with") == 0) { out->ret = ty_bool(); PARAMS1(ty_string()); }
        else if (strcmp(name, "ends_with") == 0) { out->ret = ty_bool(); PARAMS1(ty_string()); }
        else if (strcmp(name, "replace") == 0) { out->ret = ty_string(); PARAMS2(ty_string(), ty_string()); }
        else if (strcmp(name, "substring") == 0) { out->ret = ty_string(); PARAMS2(ty_int(), ty_int()); }
        else if (strcmp(name, "index_of") == 0) { out->ret = ty_int(); PARAMS1(ty_string()); }
        else if (strcmp(name, "char_at") == 0) { out->ret = ty_string(); PARAMS1(ty_int()); }
        else if (strcmp(name, "to_int") == 0) out->ret = ty_int();
        else if (strcmp(name, "to_float") == 0) out->ret = ty_float();
        else if (strcmp(name, "repeat") == 0) { out->ret = ty_string(); PARAMS1(ty_int()); }
        else if (strcmp(name, "chars") == 0) out->ret = ty_array(ty_string(), s->a);
        else return false;
        return true;
    }
    if (recv->kind == TY_MAP) {
        SType *K = recv->key, *V = recv->elem;
        if (strcmp(name, "len") == 0) out->ret = ty_int();
        else if (strcmp(name, "is_empty") == 0) out->ret = ty_bool();
        else if (strcmp(name, "keys") == 0) out->ret = ty_array(K, s->a);
        else if (strcmp(name, "values") == 0) out->ret = ty_array(V, s->a);
        else if (strcmp(name, "contains") == 0) { out->ret = ty_bool(); PARAMS1(K); }
        else if (strcmp(name, "get") == 0) { out->ret = V; PARAMS1(K); }
        else if (strcmp(name, "get_or") == 0) { out->ret = V; PARAMS2(K, V); }
        else if (strcmp(name, "remove") == 0) { out->ret = ty_bool(); PARAMS1(K); }
        else if (strcmp(name, "clear") == 0) out->ret = ty_void();
        else if (strcmp(name, "merge") == 0) { out->ret = recv; PARAMS1(recv); }
        else return false;
        return true;
    }
    if (recv->kind == TY_RANGE) {
        if (strcmp(name, "contains") == 0) { out->ret = ty_bool(); PARAMS1(ty_int()); }
        else if (strcmp(name, "to_array") == 0) out->ret = ty_array(ty_int(), s->a);
        else return false;
        return true;
    }
    return false;
#undef PARAMS1
#undef PARAMS2
}

/* ------------------------------------------------------------------ */
/* Method type for class methods (as function values).                 */
/* ------------------------------------------------------------------ */
SType *sm_method_type_of(Sema *s, FnDecl *m, SType *recv) {
    (void)recv;
    SType **params = arena_alloc(s->a, sizeof(SType *) * (size_t)(m->param_count ? m->param_count : 1));
    for (int i = 0; i < m->param_count; i++) {
        params[i] = m->params[i].typ ? sm_resolve_typeexpr(s, m->params[i].typ) : ty_any();
    }
    SType *ret;
    if (m->ret) ret = sm_resolve_typeexpr(s, m->ret);
    else {
        Sema save = *s;
        s->cur_fn = m;
        ret = sm_infer_fn_ret(s, m);
        *s = save;
    }
    return ty_fn(params, m->param_count, ret, m->is_async, s->a);
}

/* ------------------------------------------------------------------ */
/* Constructor argument checking.                                      */
/* ------------------------------------------------------------------ */
static FnDecl *class_find_init(ClassDecl *c);
static void check_ctor_args_common(Sema *s, FieldDecl *fields, int fcount,
                                   Expr **args, int argc, int line, bool is_new) {
    int required = 0;
    for (int i = 0; i < fcount; i++)
        if (!fields[i].default_expr) required++;
    if (argc != required) {
        sm_error(s, line, 0,
                 "%s expects %d argument%s (fields without defaults) but %d %s supplied",
                 is_new ? "constructor" : "constructor call",
                 required, required == 1 ? "" : "s", argc, argc == 1 ? "was" : "were");
        for (int i = 0; i < argc; i++) sm_check_expr(s, args[i]);
        return;
    }
    for (int i = 0; i < argc; i++) {
        SType *ft = fields[i].decl->ty ? fields[i].decl->ty : ty_any();
        SType *at = sm_check_expr(s, args[i]);
        if (!ty_assignable(ft, at))
            sm_error(s, args[i]->line, 0,
                     "field '%s' expects '%s', found '%s'",
                     fields[i].name, tn(ft), tn(at));
    }
}

void sm_check_class_ctor_args(Sema *s, ClassDecl *c, Expr *call, bool is_new) {
    Expr **args = is_new ? call->as.new.args : call->as.call.args;
    int argc = is_new ? call->as.new.arg_count : call->as.call.arg_count;
    /* when the class (or an ancestor) defines init(), the constructor
       arguments follow the init() signature instead */
    FnDecl *init = class_find_init(c);
    if (init) {
        if (argc != init->param_count)
            sm_error(s, call->line, 0,
                     "constructor '%s(...)' expects %d argument%s but %d %s supplied",
                     init->name, init->param_count,
                     init->param_count == 1 ? "" : "s", argc, argc == 1 ? "was" : "were");
        for (int i = 0; i < argc && i < init->param_count; i++) {
            SType *pt = init->params[i].typ ? sm_resolve_typeexpr(s, init->params[i].typ) : ty_any();
            SType *at = sm_check_expr(s, args[i]);
            if (!ty_assignable(pt, at))
                sm_error(s, args[i]->line, 0,
                         "init argument %d: expected '%s', found '%s'",
                         i + 1, tn(pt), tn(at));
        }
        return;
    }
    check_ctor_args_common(s, c->fields, c->field_count, args, argc, call->line, is_new);
}

void sm_check_struct_ctor_args(Sema *s, StructDecl *st, Expr *call, bool is_new) {
    Expr **args = is_new ? call->as.new.args : call->as.call.args;
    int argc = is_new ? call->as.new.arg_count : call->as.call.arg_count;
    check_ctor_args_common(s, st->fields, st->field_count, args, argc, call->line, is_new);
}

/* ------------------------------------------------------------------ */
/* Calls.                                                              */
/* ------------------------------------------------------------------ */
static bool find_module_member(Sema *s, const char *module_name, const char *member,
                               SemaSymbol **out) {
    for (SemaModule *m = s->modules; m; m = m->next) {
        if (strcmp(m->name, module_name) != 0) continue;
        for (SemaSymbol *x = m->exports; x; x = x->next)
            if (strcmp(x->name, member) == 0) { *out = x; return true; }
        return false;
    }
    return false;
}

/* Check a call whose callee type is known. */
static SType *check_call_signature(Sema *s, Expr *call, SType *fn_ty,
                                   const char *const *generics, int ngeneric) {
    Expr **args = call->kind == EX_CALL ? call->as.call.args : call->as.super.args;
    int argc = call->kind == EX_CALL ? call->as.call.arg_count : call->as.super.arg_count;
    int line = call->line;

    if (fn_ty->kind != TY_FN) {
        if (fn_ty->kind == TY_ANY || fn_ty->kind == TY_ERROR || fn_ty->kind == TY_VAR) {
            for (int i = 0; i < argc; i++) sm_check_expr(s, args[i]);
            return ty_any();
        }
        if (fn_ty->kind == TY_CLASS || fn_ty->kind == TY_STRUCT)
            return fn_ty; /* handled by caller */
        sm_error(s, line, 0, "value of type '%s' is not callable", tn(fn_ty));
        return ty_error();
    }

    GenBind binds[16];
    int nbinds = 0;

    if (argc != fn_ty->param_count) {
        sm_error(s, line, 0,
                 "function expects %d argument%s but %d %s supplied",
                 fn_ty->param_count, fn_ty->param_count == 1 ? "" : "s",
                 argc, argc == 1 ? "was" : "were");
        for (int i = 0; i < argc; i++) sm_check_expr(s, args[i]);
        return subst_type(fn_ty->elem, binds, nbinds, s->a);
    }

    for (int i = 0; i < argc; i++) {
        SType *pt = fn_ty->params[i];
        bool had_lambda = args[i]->kind == EX_LAMBDA && pt->kind == TY_FN;
        if (had_lambda) s->expected = pt;
        SType *at = sm_check_expr(s, args[i]);
        s->expected = NULL;

        if (pt->kind == TY_VAR) {
            if (at->kind == TY_VAR || at->kind == TY_ANY || at->kind == TY_ERROR) continue;
            int b = -1;
            for (int k = 0; k < nbinds; k++)
                if (strcmp(binds[k].name, pt->generic_name) == 0) { b = k; break; }
            if (b < 0 && nbinds < 16) {
                binds[nbinds].name = pt->generic_name;
                binds[nbinds].bound = at;
                nbinds++;
            } else if (b >= 0 && !ty_assignable(binds[b].bound, at) &&
                       !ty_assignable(at, binds[b].bound)) {
                sm_error(s, args[i]->line, 0,
                         "generic '%s' already bound to '%s' but argument %d is '%s'",
                         pt->generic_name, tn(binds[b].bound), i + 1, tn(at));
            }
            continue;
        }
        /* lambda ret/param unification with a concrete Fn param type */
        if (had_lambda && at->kind == TY_FN && pt->kind == TY_FN) {
            for (int k = 0; k < pt->param_count && k < at->param_count; k++) {
                if (pt->params[k]->kind == TY_VAR && nbinds < 16) {
                    binds[nbinds].name = pt->params[k]->generic_name;
                    binds[nbinds].bound = at->params[k];
                    nbinds++;
                }
            }
            if (pt->elem->kind == TY_VAR && at->elem->kind != TY_VAR && nbinds < 16) {
                binds[nbinds].name = pt->elem->generic_name;
                binds[nbinds].bound = at->elem;
                nbinds++;
            }
        }
        bool generic_param = type_contains_any_var(pt);
        if (!ty_assignable(pt, at) && !generic_param) {
            sm_error(s, args[i]->line, 0,
                     "argument %d: expected '%s', found '%s'",
                     i + 1, tn(pt), tn(at));
        }
    }

    for (int g = 0; g < ngeneric; g++) {
        bool bound = false;
        for (int k = 0; k < nbinds; k++)
            if (strcmp(binds[k].name, generics[g]) == 0) { bound = true; break; }
        if (!bound) {
            bool used = type_contains_var(fn_ty->elem, generics[g]);
            for (int i = 0; i < fn_ty->param_count && !used; i++)
                used = type_contains_var(fn_ty->params[i], generics[g]);
            if (used)
                sm_error(s, line, 0, "could not infer generic type '%s'", generics[g]);
        }
    }

    SType *ret = subst_type(fn_ty->elem, binds, nbinds, s->a);
    if (fn_ty->is_async) ret = ty_future(ret, s->a);
    return ret;
}

/* ------------------------------------------------------------------ */
/* Member access.                                                      */
/* ------------------------------------------------------------------ */
static FnDecl *class_find_init(ClassDecl *c) {
    for (ClassDecl *k = c; k; k = k->resolved_super)
        for (int i = 0; i < k->method_count; i++)
            if (strcmp(k->methods[i]->name, "init") == 0) return k->methods[i];
    return NULL;
}

static bool class_lookup_field(ClassDecl *c, const char *name, FieldDecl **out) {
    for (ClassDecl *k = c; k; k = k->resolved_super)
        for (int i = 0; i < k->field_count; i++)
            if (strcmp(k->fields[i].name, name) == 0) { *out = &k->fields[i]; return true; }
    return false;
}

static bool class_lookup_method(ClassDecl *c, const char *name, FnDecl **out) {
    for (ClassDecl *k = c; k; k = k->resolved_super)
        for (int i = 0; i < k->method_count; i++)
            if (strcmp(k->methods[i]->name, name) == 0) { *out = k->methods[i]; return true; }
    return false;
}

static SType *check_member(Sema *s, Expr *e) {
    SType *obj = sm_check_expr(s, e->as.member.obj);
    const char *name = e->as.member.name;

    if (obj->kind == TY_ERROR) return ty_error();
    if (obj->kind == TY_ANY || obj->kind == TY_VAR) return ty_any();

    if (obj->kind == TY_MODULE) {
        SemaSymbol *x = NULL;
        const char *mod_name = e->as.member.obj->kind == EX_IDENT
                                   ? e->as.member.obj->as.ident.name : NULL;
        if (mod_name && find_module_member(s, mod_name, name, &x)) {
            e->as.member.decl = (Decl *)x;
            return x->ty;
        }
        sm_error(s, e->line, 0, "module '%s' has no member '%s'", mod_name ? mod_name : "?", name);
        return ty_error();
    }

    if (obj->kind == TY_CLASS) {
        ClassDecl *c = obj->cls;
        FieldDecl *f;
        if (class_lookup_field(c, name, &f))
            return f->decl->ty ? f->decl->ty : ty_any();
        FnDecl *m;
        if (class_lookup_method(c, name, &m))
            return sm_method_type_of(s, m, obj);
        sm_error(s, e->line, 0, "class '%s' has no field or method '%s'", c->name, name);
        return ty_error();
    }

    if (obj->kind == TY_STRUCT) {
        StructDecl *st = obj->st;
        for (int i = 0; i < st->field_count; i++)
            if (strcmp(st->fields[i].name, name) == 0)
                return st->fields[i].decl->ty ? st->fields[i].decl->ty : ty_any();
        sm_error(s, e->line, 0, "struct '%s' has no field '%s'", st->name, name);
        return ty_error();
    }

    MethodSig sig;
    if (builtin_method(s, obj, name, &sig)) {
        e->as.member.decl = (Decl *)1; /* builtin method marker */
        return ty_fn(sig.params, sig.param_count, sig.ret, false, s->a);
    }
    sm_error(s, e->line, 0, "type '%s' has no method '%s'", tn(obj), name);
    return ty_error();
}

/* ------------------------------------------------------------------ */
/* Expressions.                                                        */
/* ------------------------------------------------------------------ */
SType *sm_check_expr(Sema *s, Expr *e) {
    switch (e->kind) {
    case EX_INT: e->ty = ty_int(); return e->ty;
    case EX_FLOAT: e->ty = ty_float(); return e->ty;
    case EX_STRING: e->ty = ty_string(); return e->ty;
    case EX_BOOL: e->ty = ty_bool(); return e->ty;
    case EX_NIL: e->ty = ty_nil(); return e->ty;

    case EX_INTERP:
        for (int i = 0; i < e->as.interp.count; i++) {
            Expr *part = e->as.interp.parts[i];
            if (part->kind != EX_STRING) sm_check_expr(s, part);
        }
        e->ty = ty_string();
        return e->ty;

    case EX_IDENT: {
        Symbol *sym = sm_scope_lookup(s, e->as.ident.name);
        if (!sym) {
            sm_error(s, e->line, 0, "unknown identifier '%s'", e->as.ident.name);
            e->ty = ty_error();
            return e->ty;
        }
        e->as.ident.decl = sym->decl;
        e->ty = sym->ty;
        return e->ty;
    }

    case EX_SELF: {
        if (!s->cur_class && !s->cur_struct) {
            sm_error(s, e->line, 0, "'self' used outside of a method");
            return ty_error();
        }
        e->ty = s->cur_class ? ty_class_in(s->cur_class, s->a) : ty_struct_in(s->cur_struct, s->a);
        return e->ty;
    }

    case EX_BINARY: {
        SType *l = sm_check_expr(s, e->as.bin.l);
        SType *r = sm_check_expr(s, e->as.bin.r);
        SType *res = sm_binary_result(s, e->as.bin.op, l, r);
        if (res->kind == TY_ERROR)
            sm_error(s, e->line, 0, "operator '%s' cannot be applied to '%s' and '%s'",
                     lx_token_name(e->as.bin.op), tn(l), tn(r));
        e->ty = res;
        return e->ty;
    }

    case EX_LOGICAL: {
        SType *l = sm_check_expr(s, e->as.logic.l);
        SType *r = sm_check_expr(s, e->as.logic.r);
        if (l->kind != TY_BOOL && l->kind != TY_ERROR && l->kind != TY_ANY)
            sm_error(s, e->line, 0, "'&&'/'||' require Bool operands, found '%s'", tn(l));
        if (r->kind != TY_BOOL && r->kind != TY_ERROR && r->kind != TY_ANY)
            sm_error(s, e->line, 0, "'&&'/'||' require Bool operands, found '%s'", tn(r));
        e->ty = ty_bool();
        return e->ty;
    }

    case EX_UNARY: {
        SType *t = sm_check_expr(s, e->as.un.e);
        if (e->as.un.op == TK_BANG) {
            if (t->kind != TY_BOOL && t->kind != TY_ERROR && t->kind != TY_ANY)
                sm_error(s, e->line, 0, "'!' requires Bool, found '%s'", tn(t));
            e->ty = ty_bool();
        } else if (e->as.un.op == TK_TILDE) {
            if (t->kind != TY_INT && t->kind != TY_ERROR)
                sm_error(s, e->line, 0, "'~' requires Int, found '%s'", tn(t));
            e->ty = ty_int();
        } else {
            if (!is_numeric(t) && t->kind != TY_ERROR && t->kind != TY_ANY)
                sm_error(s, e->line, 0, "unary '-' requires Int or Float, found '%s'", tn(t));
            e->ty = t;
        }
        return e->ty;
    }

    case EX_ASSIGN: {
        SType *vt = sm_check_expr(s, e->as.assign.value);
        Expr *target = e->as.assign.target;
        SType *tt;
        if (target->kind == EX_IDENT) {
            Symbol *sym = sm_scope_lookup(s, target->as.ident.name);
            if (!sym) {
                sm_error(s, e->line, 0, "unknown identifier '%s'", target->as.ident.name);
                return ty_error();
            }
            target->as.ident.decl = sym->decl;
            if (sym->decl && sym->decl->is_const)
                sm_error(s, e->line, 0, "cannot assign to constant '%s'", sym->name);
            tt = sym->ty;
        } else if (target->kind == EX_INDEX) {
            SType *obj = sm_check_expr(s, target->as.index.obj);
            SType *ix = sm_check_expr(s, target->as.index.idx);
            if (obj->kind == TY_ARRAY) {
                if (ix->kind != TY_INT && ix->kind != TY_ERROR && ix->kind != TY_ANY)
                    sm_error(s, e->line, 0, "array index must be Int, found '%s'", tn(ix));
                tt = obj->elem;
            } else if (obj->kind == TY_MAP) {
                if (!ty_assignable(obj->key, ix) && ix->kind != TY_ERROR)
                    sm_error(s, e->line, 0, "map key must be '%s', found '%s'", tn(obj->key), tn(ix));
                tt = obj->elem;
            } else if (obj->kind == TY_ERROR) {
                tt = ty_error();
            } else {
                sm_error(s, e->line, 0, "cannot index-assign into '%s'", tn(obj));
                tt = ty_error();
            }
        } else if (target->kind == EX_MEMBER) {
            SType *obj = sm_check_expr(s, target->as.member.obj);
            const char *fname = target->as.member.name;
            tt = ty_error();
            if (obj->kind == TY_CLASS) {
                FieldDecl *f;
                if (class_lookup_field(obj->cls, fname, &f)) {
                    if (f->is_const)
                        sm_error(s, e->line, 0, "cannot assign to constant field '%s'", fname);
                    tt = f->decl->ty ? f->decl->ty : ty_any();
                } else {
                    sm_error(s, e->line, 0, "class '%s' has no field '%s'", obj->cls->name, fname);
                }
            } else if (obj->kind == TY_STRUCT) {
                StructDecl *st = obj->st;
                bool found = false;
                for (int i = 0; i < st->field_count; i++)
                    if (strcmp(st->fields[i].name, fname) == 0) {
                        tt = st->fields[i].decl->ty ? st->fields[i].decl->ty : ty_any();
                        found = true;
                        break;
                    }
                if (!found)
                    sm_error(s, e->line, 0, "struct '%s' has no field '%s'", st->name, fname);
            } else if (obj->kind == TY_ANY) {
                tt = ty_any();
            } else {
                sm_error(s, e->line, 0, "cannot set field on '%s'", tn(obj));
            }
        } else {
            sm_error(s, e->line, 0, "invalid assignment target");
            return ty_error();
        }

        if (e->as.assign.op != TK_ASSIGN) {
            TokenKind op;
            switch (e->as.assign.op) {
            case TK_PLUSEQ: op = TK_PLUS; break;
            case TK_MINUSEQ: op = TK_MINUS; break;
            case TK_STAREQ: op = TK_STAR; break;
            case TK_SLASHEQ: op = TK_SLASH; break;
            case TK_PERCENTEQ: op = TK_PERCENT; break;
            case TK_AMPEQ: op = TK_AMP; break;
            case TK_PIPEEQ: op = TK_PIPE; break;
            case TK_CARETEQ: op = TK_CARET; break;
            case TK_SHLEQ: op = TK_SHL; break;
            default: op = TK_SHR; break;
            }
            SType *res = sm_binary_result(s, op, tt, vt);
            if (res->kind == TY_ERROR)
                sm_error(s, e->line, 0, "operator '%s' cannot be applied to '%s' and '%s'",
                         lx_token_name(op), tn(tt), tn(vt));
        } else if (!ty_assignable(tt, vt)) {
            sm_error(s, e->line, 0, "cannot assign '%s' to '%s'", tn(vt), tn(tt));
        }
        e->ty = tt;
        return e->ty;
    }

    case EX_INDEX: {
        SType *obj = sm_check_expr(s, e->as.index.obj);
        SType *ix = sm_check_expr(s, e->as.index.idx);
        if (obj->kind == TY_ARRAY) {
            if (ix->kind != TY_INT && ix->kind != TY_ERROR && ix->kind != TY_ANY)
                sm_error(s, e->line, 0, "array index must be Int, found '%s'", tn(ix));
            e->ty = obj->elem;
        } else if (obj->kind == TY_MAP) {
            if (!ty_assignable(obj->key, ix) && ix->kind != TY_ERROR)
                sm_error(s, e->line, 0, "map key must be '%s', found '%s'", tn(obj->key), tn(ix));
            e->ty = obj->elem;
        } else if (obj->kind == TY_STRING) {
            if (ix->kind != TY_INT && ix->kind != TY_ERROR)
                sm_error(s, e->line, 0, "string index must be Int");
            e->ty = ty_string();
        } else if (obj->kind == TY_ANY || obj->kind == TY_VAR) {
            e->ty = ty_any();
        } else {
            sm_error(s, e->line, 0, "cannot index into '%s'", tn(obj));
            e->ty = ty_error();
        }
        return e->ty;
    }

    case EX_MEMBER:
        e->ty = check_member(s, e);
        return e->ty;

    case EX_CALL: {
        Expr *callee = e->as.call.callee;

        if (callee->kind == EX_IDENT) {
            const char *nm = callee->as.ident.name;
            Symbol *sym = sm_scope_lookup(s, nm);

            /* German builtin spellings behave exactly like their English
               twins (druck -> print, starte -> spawn, ...) */
            static const struct { const char *de, *en; } B_ALIAS[] = {
                {"druck", "print"}, {"drucke", "print"}, {"sag", "print"},
                {"sage", "print"}, {"say", "print"},
                {"pruefe", "assert"}, {"starte", "spawn"},
                {NULL, NULL}
            };
            for (int bi = 0; B_ALIAS[bi].de; bi++)
                if (strcmp(nm, B_ALIAS[bi].de) == 0) { nm = B_ALIAS[bi].en; break; }

            /* variadic built-ins */
            if (sym && sym->decl && sym->decl->kind == DK_BUILTIN) {
                if (strcmp(nm, "print") == 0 || strcmp(nm, "assert") == 0) {
                    for (int i = 0; i < e->as.call.arg_count; i++)
                        sm_check_expr(s, e->as.call.args[i]);
                    e->ty = ty_void();
                    return e->ty;
                }
                if (strcmp(nm, "input") == 0 || strcmp(nm, "ask") == 0 ||
                    strcmp(nm, "eingabe") == 0 || strcmp(nm, "frage") == 0) {
                    /* optional prompt, returns the entered line as Text */
                    for (int i = 0; i < e->as.call.arg_count; i++)
                        sm_check_expr(s, e->as.call.args[i]);
                    e->ty = ty_string();
                    return e->ty;
                }
                if (strcmp(nm, "spawn") == 0) {
                    if (e->as.call.arg_count != 1) {
                        sm_error(s, e->line, 0, "spawn() takes exactly one argument");
                        for (int i = 0; i < e->as.call.arg_count; i++) sm_check_expr(s, e->as.call.args[i]);
                        e->ty = ty_error();
                        return e->ty;
                    }
                    SType *at = sm_check_expr(s, e->as.call.args[0]);
                    if (at->kind == TY_FN) e->ty = ty_future(at->elem, s->a);
                    else if (at->kind == TY_FUTURE) e->ty = at;
                    else if (at->kind == TY_ANY || at->kind == TY_ERROR || at->kind == TY_VAR)
                        e->ty = ty_any();
                    else {
                        sm_error(s, e->line, 0, "spawn() expects a function or Future, found '%s'", tn(at));
                        e->ty = ty_error();
                    }
                    return e->ty;
                }
                /* other built-ins: check against their declared sig */
                if (sym->ty->kind == TY_FN) {
                    e->ty = check_call_signature(s, e, sym->ty, NULL, 0);
                    return e->ty;
                }
            }

            if (!sym) {
                sm_error(s, e->line, 0, "unknown function '%s'", nm);
                for (int i = 0; i < e->as.call.arg_count; i++) sm_check_expr(s, e->as.call.args[i]);
                e->ty = ty_error();
                return e->ty;
            }
            callee->as.ident.decl = sym->decl;
            if (sym->decl && sym->decl->kind == DK_CLASS) {
                ClassDecl *c = (ClassDecl *)sym->decl->owner;
                sm_check_class_ctor_args(s, c, e, false);
                e->ty = ty_class_in(c, s->a);
                return e->ty;
            }
            if (sym->decl && sym->decl->kind == DK_STRUCT) {
                StructDecl *st = (StructDecl *)sym->decl->owner;
                sm_check_struct_ctor_args(s, st, e, false);
                e->ty = ty_struct_in(st, s->a);
                return e->ty;
            }
            const char *const *gens = NULL;
            int ng = 0;
            if (sym->decl && sym->decl->kind == DK_FN) {
                FnDecl *fd = (FnDecl *)sym->decl->owner;
                if (fd) { gens = fd->generics; ng = fd->generic_count; }
            }
            e->ty = check_call_signature(s, e, sym->ty, gens, ng);
            return e->ty;
        }

        if (callee->kind == EX_MEMBER) {
            SType *mt = sm_check_expr(s, callee);
            e->ty = check_call_signature(s, e, mt, NULL, 0);
            return e->ty;
        }

        SType *ft = sm_check_expr(s, callee);
        e->ty = check_call_signature(s, e, ft, NULL, 0);
        return e->ty;
    }

    case EX_NEW: {
        Symbol *sym = sm_scope_lookup(s, e->as.new.name);
        if (!sym || !(sym->decl && (sym->decl->kind == DK_CLASS || sym->decl->kind == DK_STRUCT))) {
            sm_error(s, e->line, 0, "unknown class '%s'", e->as.new.name);
            for (int i = 0; i < e->as.new.arg_count; i++) sm_check_expr(s, e->as.new.args[i]);
            e->ty = ty_error();
            return e->ty;
        }
        e->as.new.decl = sym->decl;
        if (sym->decl->kind == DK_CLASS) {
            ClassDecl *c = (ClassDecl *)sym->decl->owner;
            sm_check_class_ctor_args(s, c, e, true);
            e->ty = ty_class_in(c, s->a);
        } else {
            StructDecl *st = (StructDecl *)sym->decl->owner;
            sm_check_struct_ctor_args(s, st, e, true);
            e->ty = ty_struct_in(st, s->a);
        }
        return e->ty;
    }

    case EX_ARRAY: {
        SType *elem = NULL;
        for (int i = 0; i < e->as.array.count; i++) {
            SType *t = sm_check_expr(s, e->as.array.elems[i]);
            if (!elem) { elem = t; continue; }
            if (ty_equal(elem, t)) continue;
            if (elem->kind == TY_FLOAT && t->kind == TY_INT) { elem = ty_float(); continue; }
            if (elem->kind == TY_INT && t->kind == TY_FLOAT) { elem = ty_float(); continue; }
            if (elem->kind == TY_CLASS && t->kind == TY_CLASS) { elem = ty_any(); continue; }
            if (ty_assignable(elem, t) || ty_assignable(t, elem)) continue;
            if (elem->kind != TY_ERROR && t->kind != TY_ERROR)
                sm_error(s, e->as.array.elems[i]->line, 0,
                         "array elements must share one type: found '%s' and '%s'",
                         tn(elem), tn(t));
            elem = ty_any();
        }
        e->ty = ty_array(elem ? elem : ty_any(), s->a);
        return e->ty;
    }

    case EX_MAP: {
        SType *v = NULL;
        for (int i = 0; i < e->as.map.count; i++) {
            SType *vt = sm_check_expr(s, e->as.map.pairs[i].val);
            if (!v) { v = vt; continue; }
            if (ty_equal(v, vt)) continue;
            if (v->kind == TY_FLOAT && vt->kind == TY_INT) { v = ty_float(); continue; }
            if (v->kind == TY_INT && vt->kind == TY_FLOAT) { v = ty_float(); continue; }
            if (ty_assignable(v, vt) || ty_assignable(vt, v)) continue;
            /* heterogeneous map literals widen to Map<String, Any> */
            v = ty_any();
        }
        e->ty = ty_map(ty_string(), v ? v : ty_any(), s->a);
        return e->ty;
    }

    case EX_RANGE: {
        SType *lo = sm_check_expr(s, e->as.range.lo);
        SType *hi = sm_check_expr(s, e->as.range.hi);
        if ((lo->kind != TY_INT && lo->kind != TY_ERROR && lo->kind != TY_ANY) ||
            (hi->kind != TY_INT && hi->kind != TY_ERROR && hi->kind != TY_ANY))
            sm_error(s, e->line, 0, "range bounds must be Int, found '%s' and '%s'", tn(lo), tn(hi));
        e->ty = ty_range(s->a);
        return e->ty;
    }

    case EX_LAMBDA: {
        SType *expected = s->expected;
        Scope *outer = s->scope;
        s->scope = sm_scope_new(s, outer);
        SType **params = arena_alloc(s->a, sizeof(SType *) * (size_t)(e->as.lambda.param_count ? e->as.lambda.param_count : 1));
        for (int i = 0; i < e->as.lambda.param_count; i++) {
            Param *p = &e->as.lambda.params[i];
            SType *pt;
            if (p->typ) pt = sm_resolve_typeexpr(s, p->typ);
            else if (expected && i < expected->param_count) pt = expected->params[i];
            else {
                /* Farx 3.0: untyped lambda parameters are dynamic (Any) */
                pt = ty_any();
            }
            if (!p->decl) {
                p->decl = arena_alloc(s->a, sizeof(Decl));
                memset(p->decl, 0, sizeof(Decl));
                p->decl->kind = DK_PARAM;
                p->decl->name = p->name;
                p->decl->owner = s->cur_fn;
            }
            p->decl->ty = pt;
            sm_scope_declare(s, s->scope, p->name, p->decl, pt, e->line);
            params[i] = pt;
        }
        SType *body_ty;
        if (e->as.lambda.is_block) {
            Stmt *blk = ast_stmt(ST_BLOCK, e->line, e->col, s->a);
            blk->as.block.stmts = e->as.block.stmts;
            blk->as.block.count = e->as.block.count;
            body_ty = sm_block_value(s, blk);
        } else {
            body_ty = sm_check_expr(s, e->as.lambda.body);
        }
        s->scope = outer;
        e->ty = ty_fn(params, e->as.lambda.param_count, body_ty ? body_ty : ty_void(), false, s->a);
        return e->ty;
    }

    case EX_IF: {
        SType *cond = sm_check_expr(s, e->as.if_expr.cond);
        if (cond->kind != TY_BOOL && cond->kind != TY_ERROR)
            sm_error(s, e->line, 0, "'if' condition must be Bool, found '%s'", tn(cond));
        SType *a = sm_block_value(s, e->as.if_expr.then_b);
        SType *b = e->as.if_expr.else_b ? sm_block_value(s, e->as.if_expr.else_b) : ty_void();
        if (ty_equal(a, b)) e->ty = a;
        else if (a->kind == TY_VOID) e->ty = b;
        else e->ty = a;
        return e->ty;
    }

    case EX_MATCH: {
        SType *subject = sm_check_expr(s, e->as.match.subject);
        SType *result = NULL;
        for (int i = 0; i < e->as.match.arm_count; i++) {
            MatchArm *arm = &e->as.match.arms[i];
            Scope *outer = s->scope;
            s->scope = sm_scope_new(s, outer);
            for (int j = 0; j < arm->pattern_count; j++) {
                Pattern *pt = arm->patterns[j];
                if (pt->kind == PT_LITERAL) {
                    SType *lt = sm_check_expr(s, pt->literal);
                    if (subject->kind != TY_ANY && subject->kind != TY_ERROR &&
                        lt->kind != TY_ERROR && !ty_assignable(subject, lt) &&
                        !ty_assignable(lt, subject))
                        sm_error(s, pt->line, 0,
                                 "pattern type '%s' does not match subject type '%s'",
                                 tn(lt), tn(subject));
                } else if (pt->kind == PT_BINDING) {
                    Decl *d = arena_alloc(s->a, sizeof(Decl));
                    memset(d, 0, sizeof(Decl));
                    d->kind = DK_VAR;
                    d->name = pt->bind;
                    d->ty = subject;
                    d->owner = s->cur_fn;
                    pt->decl = d;
                    sm_scope_declare(s, s->scope, pt->bind, d, subject, pt->line);
                } else if (pt->kind == PT_TYPE) {
                    sm_resolve_typeexpr(s, pt->typ);
                } else if (pt->kind == PT_ARRAY) {
                    if (subject->kind != TY_ARRAY && subject->kind != TY_ERROR)
                        sm_error(s, pt->line, 0, "array pattern requires an Array subject, found '%s'", tn(subject));
                    SType *et = subject->kind == TY_ARRAY ? subject->elem : ty_any();
                    for (int k = 0; k < pt->elem_count; k++) {
                        Pattern *el = pt->elems[k];
                        if (el->kind == PT_BINDING) {
                            Decl *d = arena_alloc(s->a, sizeof(Decl));
                            memset(d, 0, sizeof(Decl));
                            d->kind = DK_VAR;
                            d->name = el->bind;
                            d->ty = et;
                            d->owner = s->cur_fn;
                            el->decl = d;
                            sm_scope_declare(s, s->scope, el->bind, d, et, el->line);
                        } else if (el->kind == PT_LITERAL)
                            sm_check_expr(s, el->literal);
                    }
                    if (pt->rest_bind) {
                        Decl *d = arena_alloc(s->a, sizeof(Decl));
                        memset(d, 0, sizeof(Decl));
                        d->kind = DK_VAR;
                        d->name = pt->rest_bind;
                        d->ty = et;
                        d->owner = s->cur_fn;
                        pt->decl = d;
                        sm_scope_declare(s, s->scope, pt->rest_bind, d, et, pt->line);
                    }
                }
            }
            if (arm->guard) {
                SType *g = sm_check_expr(s, arm->guard);
                if (g->kind != TY_BOOL && g->kind != TY_ERROR)
                    sm_error(s, arm->line, 0, "match guard must be Bool");
            }
            SType *bt = sm_check_expr(s, arm->body);
            if (!result) result = bt;
            else if (!ty_equal(result, bt)) {
                if (result->kind != TY_ERROR && bt->kind != TY_ERROR &&
                    result->kind != TY_VOID && bt->kind != TY_VOID)
                    sm_error(s, arm->line, 0,
                             "match arms have different types: '%s' vs '%s'", tn(result), tn(bt));
                if (result->kind == TY_VOID) result = bt;
            }
            s->scope = outer;
        }
        e->ty = result ? result : ty_void();
        return e->ty;
    }

    case EX_IS: {
        sm_check_expr(s, e->as.is.e);
        sm_resolve_typeexpr(s, e->as.is.typ);
        e->ty = ty_bool();
        return e->ty;
    }

    case EX_AS: {
        SType *src = sm_check_expr(s, e->as.as.e);
        SType *dst = sm_resolve_typeexpr(s, e->as.as.typ);
        bool ok = ty_assignable(dst, src) || ty_assignable(src, dst);
        bool cast_pair =
            (is_numeric(src) && is_numeric(dst)) ||
            (src->kind == TY_STRING && is_numeric(dst)) ||
            (is_numeric(src) && dst->kind == TY_STRING) ||
            (src->kind == TY_BOOL && dst->kind == TY_STRING) ||
            (src->kind == TY_CLASS && dst->kind == TY_CLASS) ||
            src->kind == TY_ANY || dst->kind == TY_ANY || dst->kind == TY_STRING;
        if (!ok && !cast_pair && src->kind != TY_ERROR && dst->kind != TY_ERROR)
            sm_error(s, e->line, 0, "cannot cast '%s' to '%s'", tn(src), tn(dst));
        e->ty = dst;
        return e->ty;
    }

    case EX_SUPER: {
        if (!s->cur_class || !s->cur_class->resolved_super) {
            sm_error(s, e->line, 0, "'super' used in a class without a parent");
            for (int i = 0; i < e->as.super.arg_count; i++) sm_check_expr(s, e->as.super.args[i]);
            return ty_error();
        }
        ClassDecl *sup = s->cur_class->resolved_super;
        FnDecl *m = NULL;
        if (!e->as.super.is_init) {
            if (!class_lookup_method(sup, e->as.super.name, &m)) {
                sm_error(s, e->line, 0, "super class has no method '%s'", e->as.super.name);
                for (int i = 0; i < e->as.super.arg_count; i++) sm_check_expr(s, e->as.super.args[i]);
                return ty_error();
            }
        }
        /* check args against the super method signature (or init: any) */
        if (m) {
            SType *mt = sm_method_type_of(s, m, ty_class_in(sup, s->a));
            if (e->as.super.arg_count != mt->param_count)
                sm_error(s, e->line, 0, "super.%s expects %d arguments, found %d",
                         e->as.super.name, mt->param_count, e->as.super.arg_count);
            for (int i = 0; i < e->as.super.arg_count && i < mt->param_count; i++) {
                SType *at = sm_check_expr(s, e->as.super.args[i]);
                if (!ty_assignable(mt->params[i], at))
                    sm_error(s, e->as.super.args[i]->line, 0,
                             "super.%s argument %d: expected '%s', found '%s'",
                             e->as.super.name, i + 1, tn(mt->params[i]), tn(at));
            }
            e->ty = mt->elem;
        } else {
            for (int i = 0; i < e->as.super.arg_count; i++) sm_check_expr(s, e->as.super.args[i]);
            e->ty = ty_void();
        }
        return e->ty;
    }

    case EX_AWAIT: {
        SType *t = sm_check_expr(s, e->as.await.e);
        if (t->kind == TY_FUTURE) e->ty = t->elem;
        else if (t->kind == TY_ANY || t->kind == TY_VAR) e->ty = ty_any();
        else if (t->kind == TY_ERROR) e->ty = ty_error();
        else {
            sm_error(s, e->line, 0, "'await' expects a Future, found '%s'", tn(t));
            e->ty = t;
        }
        return e->ty;
    }

    case EX_BLOCK: {
        Stmt *blk = ast_stmt(ST_BLOCK, e->line, e->col, s->a);
        blk->as.block.stmts = e->as.block.stmts;
        blk->as.block.count = e->as.block.count;
        e->ty = sm_block_value(s, blk);
        return e->ty;
    }
    }
    e->ty = ty_error();
    return e->ty;
}
