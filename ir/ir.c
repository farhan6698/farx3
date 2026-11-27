/*
 * Farx - IR builder: lowers the sema-checked AST into linear
 * register-based IR with symbolic labels, closures and upvalues.
 *
 * Register model: slot 0 is reserved (self for methods), parameters
 * start at slot 1, locals are allocated on demand and reclaimed when
 * their lexical scope exits.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "ir.h"

/* ------------------------------------------------------------------ */
/* Builder state.                                                      */
/* ------------------------------------------------------------------ */
typedef struct RegScope {
    Decl *decl;
    int reg;
    struct RegScope *next;
} RegScope;

typedef struct LoopCtx {
    int break_label;
    int continue_label;
    struct LoopCtx *prev;
} LoopCtx;

typedef struct Builder {
    Arena *a;
    Errors *errs;
    const char *file;
    struct Builder *parent;
    IrFunc *fn;
    RegScope *regs;
    int scope_mark;
    int next_reg;
    int max_reg; /* high-water mark: survives scope exits */
    LoopCtx *loop;
} Builder;

static IrModule *g_mod = NULL;

static int emit(Builder *b, IrKind kind, int line) {
    IrFunc *f = b->fn;
    if (f->op_count >= f->op_cap) {
        f->op_cap = f->op_cap ? f->op_cap * 2 : 32;
        f->ops = xrealloc(f->ops, (size_t)f->op_cap * sizeof(IrOp));
    }
    IrOp *op = &f->ops[f->op_count];
    memset(op, 0, sizeof(IrOp));
    op->kind = kind;
    op->line = line;
    return f->op_count++;
}

static int new_label(Builder *b) { return b->fn->label_count++; }
static int alloc_reg(Builder *b) {
    int r = b->next_reg++;
    if (r > b->max_reg) b->max_reg = r;
    return r;
}

static void enter_scope(Builder *b, int *saved) { *saved = b->next_reg; }
static void exit_scope(Builder *b, int saved) {
    RegScope **p = &b->regs;
    while (*p) {
        if ((*p)->reg >= saved) *p = (*p)->next;
        else p = &(*p)->next;
    }
    if (b->next_reg > saved) b->next_reg = saved;
}

static void bind_reg(Builder *b, Decl *decl, int reg) {
    RegScope *rs = arena_alloc(b->a, sizeof(RegScope));
    rs->decl = decl;
    rs->reg = reg;
    rs->next = b->regs;
    b->regs = rs;
}

static int local_reg(Builder *b, Decl *decl, bool *found) {
    for (RegScope *rs = b->regs; rs; rs = rs->next)
        if (rs->decl == decl) { *found = true; return rs->reg; }
    *found = false;
    return -1;
}

static Builder *owning_builder(Builder *b, Decl *decl) {
    for (Builder *k = b; k; k = k->parent) {
        bool found;
        local_reg(k, decl, &found);
        if (found) return k;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Upvalue tables (side storage keyed by IrFunc pointer).              */
/* ------------------------------------------------------------------ */
typedef struct FnUpvals { IrFunc *fn; IrUpval *items; int len, cap; } FnUpvals;
static FnUpvals *g_upval_tables = NULL;
static int g_upval_tables_len = 0, g_upval_tables_cap = 0;

static FnUpvals *upvals_for(IrFunc *f) {
    for (int i = 0; i < g_upval_tables_len; i++)
        if (g_upval_tables[i].fn == f) return &g_upval_tables[i];
    if (g_upval_tables_len >= g_upval_tables_cap) {
        g_upval_tables_cap = g_upval_tables_cap ? g_upval_tables_cap * 2 : 8;
        g_upval_tables = xrealloc(g_upval_tables, (size_t)g_upval_tables_cap * sizeof(FnUpvals));
    }
    FnUpvals *t = &g_upval_tables[g_upval_tables_len++];
    t->fn = f; t->items = NULL; t->len = 0; t->cap = 0;
    return t;
}

static int upval_dedup(IrFunc *f, IrUpval up) {
    FnUpvals *t = upvals_for(f);
    for (int i = 0; i < t->len; i++)
        if (t->items[i].decl == up.decl) return i;
    if (t->len >= t->cap) {
        t->cap = t->cap ? t->cap * 2 : 4;
        t->items = xrealloc(t->items, (size_t)t->cap * sizeof(IrUpval));
    }
    t->items[t->len++] = up;
    return t->len - 1;
}

int ir_upvals_of(IrFunc *f, IrUpval **out) {
    FnUpvals *t = upvals_for(f);
    *out = t->items;
    return t->len;
}

static IrUpval resolve_capture(Builder *b, Decl *decl) {
    bool found;
    int reg = local_reg(b, decl, &found);
    if (found) {
        IrUpval up;
        up.from_parent_slot = true;
        up.index = reg;
        up.decl = decl;
        return up;
    }
    if (!b->parent) {
        err_add(b->errs, b->file, 0, 0, "internal: cannot resolve capture of '%s'", decl->name);
        IrUpval up = { false, 0, decl };
        return up;
    }
    IrUpval parent_up = resolve_capture(b->parent, decl);
    int idx = upval_dedup(b->fn, parent_up);
    IrUpval up;
    up.from_parent_slot = false;
    up.index = idx;
    up.decl = decl;
    return up;
}

/* ------------------------------------------------------------------ */
/* Small emitters.                                                     */
/* ------------------------------------------------------------------ */
static int emit_load_int(Builder *b, i64 v, int line) {
    int dst = alloc_reg(b);
    int op = emit(b, IR_LOAD_CONST, line);
    b->fn->ops[op].dst = dst;
    b->fn->ops[op].iconst = v;
    return dst;
}
static int emit_load_float(Builder *b, f64 v, int line) {
    int dst = alloc_reg(b);
    int op = emit(b, IR_LOAD_CONST, line);
    b->fn->ops[op].dst = dst;
    b->fn->ops[op].fconst = v;
    b->fn->ops[op].flag = true;
    return dst;
}
static int emit_load_str(Builder *b, const char *s, int line) {
    int dst = alloc_reg(b);
    int op = emit(b, IR_LOAD_CONST, line);
    b->fn->ops[op].dst = dst;
    b->fn->ops[op].sconst = s;
    return dst;
}
static int emit_load_nil(Builder *b, int line) {
    int dst = alloc_reg(b);
    int op = emit(b, IR_LOAD_CONST, line);
    b->fn->ops[op].dst = dst;
    b->fn->ops[op].aux = 1; /* nil marker */
    return dst;
}

/* ------------------------------------------------------------------ */
/* Forward declarations.                                               */
/* ------------------------------------------------------------------ */
static int build_expr(Builder *b, Expr *e);
static void build_stmt(Builder *b, Stmt *st);
static IrFunc *build_function(Builder *parent, FnDecl *fn, bool is_method,
                              const char *name, Stmt *body);
static void build_pattern_check(Builder *b, Pattern *pt, int src, int fail_label);

static void mod_push_func(IrFunc *f) {
    if (g_mod->count >= g_mod->cap) {
        g_mod->cap = g_mod->cap ? g_mod->cap * 2 : 16;
        g_mod->funcs = xrealloc(g_mod->funcs, (size_t)g_mod->cap * sizeof(IrFunc *));
    }
    f->id = g_mod->count;
    g_mod->funcs[g_mod->count++] = f;
}

/* ------------------------------------------------------------------ */
/* Identifiers.                                                        */
/* ------------------------------------------------------------------ */
static int build_ident(Builder *b, Expr *e) {
    Decl *decl = e->as.ident.decl;
    if (getenv("FARX_DEBUG") && decl && strcmp(e->as.ident.name, "i") == 0) {
        bool found;
        int rr = local_reg(b, decl, &found);
        fprintf(stderr, "[ident %s] decl=%p found=%d reg=%d\n", e->as.ident.name, (void*)decl, found, rr);
        for (Builder *k = b; k; k = k->parent) {
            fprintf(stderr, "  builder fn=%s regs:", k->fn->name);
            for (RegScope *rs = k->regs; rs; rs = rs->next)
                fprintf(stderr, " %s@r%d", rs->decl->name ? rs->decl->name : "?", rs->reg);
            fprintf(stderr, "\n");
        }
    }
    if (decl) {
        bool found;
        int reg = local_reg(b, decl, &found);
        if (found) return reg;
        if (owning_builder(b, decl)) {
            IrUpval up = resolve_capture(b, decl);
            int idx = up.from_parent_slot ? upval_dedup(b->fn, up) : up.index;
            decl->captured = true;
            int dst = alloc_reg(b);
            int op = emit(b, IR_LOAD_UPVAL, e->line);
            b->fn->ops[op].dst = dst;
            b->fn->ops[op].aux = idx;
            return dst;
        }
    }
    int dst = alloc_reg(b);
    int op = emit(b, IR_LOAD_GLOBAL, e->line);
    b->fn->ops[op].dst = dst;
    b->fn->ops[op].name = e->as.ident.name;
    return dst;
}

/* ------------------------------------------------------------------ */
/* Calls.                                                              */
/* ------------------------------------------------------------------ */
static int build_call(Builder *b, Expr *e) {
    Expr *callee = e->as.call.callee;
    int dst = alloc_reg(b);

    if (callee->kind == EX_IDENT && callee->as.ident.decl &&
        (callee->as.ident.decl->kind == DK_CLASS || callee->as.ident.decl->kind == DK_STRUCT)) {
        int n = e->as.call.arg_count;
        int *regs = arena_alloc(b->a, sizeof(int) * (size_t)(n ? n : 1));
        for (int i = 0; i < n; i++) regs[i] = build_expr(b, e->as.call.args[i]);
        int op = emit(b, IR_NEW_INSTANCE, e->line);
        b->fn->ops[op].dst = dst;
        if (callee->as.ident.decl->kind == DK_STRUCT) {
            b->fn->ops[op].st = (StructDecl *)callee->as.ident.decl->owner;
            b->fn->ops[op].flag = true;
        } else {
            b->fn->ops[op].cls = (ClassDecl *)callee->as.ident.decl->owner;
        }
        b->fn->ops[op].args = regs;
        b->fn->ops[op].arg_count = n;
        return dst;
    }

    if (callee->kind == EX_MEMBER) {
        int obj = build_expr(b, callee->as.member.obj);
        int n = e->as.call.arg_count;
        int *regs = arena_alloc(b->a, sizeof(int) * (size_t)(n ? n : 1));
        for (int i = 0; i < n; i++) regs[i] = build_expr(b, e->as.call.args[i]);
        int op = emit(b, IR_CALL_METHOD, e->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].a = obj;
        b->fn->ops[op].name = callee->as.member.name;
        b->fn->ops[op].args = regs;
        b->fn->ops[op].arg_count = n;
        return dst;
    }

    int fnreg = build_expr(b, callee);
    int n = e->as.call.arg_count;
    int *regs = arena_alloc(b->a, sizeof(int) * (size_t)(n ? n : 1));
    for (int i = 0; i < n; i++) regs[i] = build_expr(b, e->as.call.args[i]);
    int op = emit(b, IR_CALL, e->line);
    b->fn->ops[op].dst = dst;
    b->fn->ops[op].a = fnreg;
    b->fn->ops[op].args = regs;
    b->fn->ops[op].arg_count = n;
    return dst;
}

/* ------------------------------------------------------------------ */
/* Assignment.                                                         */
/* ------------------------------------------------------------------ */
static TokenKind compound_op(TokenKind assign_op) {
    switch (assign_op) {
    case TK_PLUSEQ: return TK_PLUS;
    case TK_MINUSEQ: return TK_MINUS;
    case TK_STAREQ: return TK_STAR;
    case TK_SLASHEQ: return TK_SLASH;
    case TK_PERCENTEQ: return TK_PERCENT;
    case TK_AMPEQ: return TK_AMP;
    case TK_PIPEEQ: return TK_PIPE;
    case TK_CARETEQ: return TK_CARET;
    case TK_SHLEQ: return TK_SHL;
    default: return TK_SHR;
    }
}

static void store_ident(Builder *b, Expr *target, int valreg, TokenKind op, int line) {
    Decl *decl = target->as.ident.decl;
    bool found = false;
    int reg = decl ? local_reg(b, decl, &found) : -1;
    if (found) {
        if (op == TK_ASSIGN) {
            int m = emit(b, IR_MOVE, line);
            b->fn->ops[m].dst = reg;
            b->fn->ops[m].a = valreg;
        } else {
            int t = emit(b, IR_BINOP, line);
            b->fn->ops[t].dst = reg;
            b->fn->ops[t].a = reg;
            b->fn->ops[t].b = valreg;
            b->fn->ops[t].aux = compound_op(op);
        }
        return;
    }
    if (decl && owning_builder(b, decl)) {
        /* assignment to a captured outer local */
        IrUpval up = resolve_capture(b, decl);
        int idx = up.from_parent_slot ? upval_dedup(b->fn, up) : up.index;
        decl->captured = true;
        int src = valreg;
        if (op != TK_ASSIGN) {
            int cur = alloc_reg(b);
            int ld = emit(b, IR_LOAD_UPVAL, line);
            b->fn->ops[ld].dst = cur;
            b->fn->ops[ld].aux = idx;
            int t = emit(b, IR_BINOP, line);
            b->fn->ops[t].dst = cur;
            b->fn->ops[t].a = cur;
            b->fn->ops[t].b = valreg;
            b->fn->ops[t].aux = compound_op(op);
            src = cur;
        }
        int st = emit(b, IR_STORE_UPVAL, line);
        b->fn->ops[st].a = src;
        b->fn->ops[st].aux = idx;
        return;
    }
    /* global variable */
    if (op != TK_ASSIGN) {
        int g = alloc_reg(b);
        int ld = emit(b, IR_LOAD_GLOBAL, line);
        b->fn->ops[ld].dst = g;
        b->fn->ops[ld].name = target->as.ident.name;
        int t = emit(b, IR_BINOP, line);
        b->fn->ops[t].dst = g;
        b->fn->ops[t].a = g;
        b->fn->ops[t].b = valreg;
        b->fn->ops[t].aux = compound_op(op);
        int st = emit(b, IR_SET_GLOBAL, line);
        b->fn->ops[st].name = target->as.ident.name;
        b->fn->ops[st].dst = g;
        return;
    }
    int st = emit(b, IR_SET_GLOBAL, line);
    b->fn->ops[st].name = target->as.ident.name;
    b->fn->ops[st].dst = valreg;
}

static int build_assign(Builder *b, Expr *e) {
    Expr *target = e->as.assign.target;
    int valreg = build_expr(b, e->as.assign.value);
    if (target->kind == EX_IDENT) {
        store_ident(b, target, valreg, e->as.assign.op, e->line);
        return valreg;
    }
    if (target->kind == EX_INDEX) {
        int obj = build_expr(b, target->as.index.obj);
        int idx = build_expr(b, target->as.index.idx);
        if (e->as.assign.op != TK_ASSIGN) {
            int cur = alloc_reg(b);
            int g = emit(b, IR_INDEX_GET, e->line);
            b->fn->ops[g].dst = cur;
            b->fn->ops[g].a = obj;
            b->fn->ops[g].b = idx;
            int t = emit(b, IR_BINOP, e->line);
            b->fn->ops[t].dst = cur;
            b->fn->ops[t].a = cur;
            b->fn->ops[t].b = valreg;
            b->fn->ops[t].aux = compound_op(e->as.assign.op);
            valreg = cur;
        }
        int s = emit(b, IR_INDEX_SET, e->line);
        b->fn->ops[s].a = obj;
        b->fn->ops[s].b = idx;
        b->fn->ops[s].dst = valreg;
        return valreg;
    }
    if (target->kind == EX_MEMBER) {
        int obj = build_expr(b, target->as.member.obj);
        if (e->as.assign.op != TK_ASSIGN) {
            int cur = alloc_reg(b);
            int g = emit(b, IR_PROP_GET, e->line);
            b->fn->ops[g].dst = cur;
            b->fn->ops[g].a = obj;
            b->fn->ops[g].name = target->as.member.name;
            int t = emit(b, IR_BINOP, e->line);
            b->fn->ops[t].dst = cur;
            b->fn->ops[t].a = cur;
            b->fn->ops[t].b = valreg;
            b->fn->ops[t].aux = compound_op(e->as.assign.op);
            valreg = cur;
        }
        int s = emit(b, IR_PROP_SET, e->line);
        b->fn->ops[s].a = obj;
        b->fn->ops[s].name = target->as.member.name;
        b->fn->ops[s].dst = valreg;
        return valreg;
    }
    err_add(b->errs, b->file, e->line, 0, "internal: invalid assignment target in IR");
    return valreg;
}

/* ------------------------------------------------------------------ */
/* Patterns.                                                           */
/* ------------------------------------------------------------------ */
static void build_pattern_check(Builder *b, Pattern *pt, int src, int fail_label) {
    switch (pt->kind) {
    case PT_LITERAL: {
        Expr *lit = pt->literal;
        int litreg;
        if (lit->kind == EX_INT) litreg = emit_load_int(b, lit->as.int_lit.v, pt->line);
        else if (lit->kind == EX_FLOAT) litreg = emit_load_float(b, lit->as.float_lit.v, pt->line);
        else if (lit->kind == EX_STRING) litreg = emit_load_str(b, lit->as.str_lit.raw, pt->line);
        else if (lit->kind == EX_BOOL) litreg = emit_load_int(b, lit->as.bool_lit.v ? 1 : 0, pt->line);
        else if (lit->kind == EX_NIL) {
            int t = emit_load_nil(b, pt->line);
            int eq = alloc_reg(b);
            int c = emit(b, IR_BINOP, pt->line);
            b->fn->ops[c].dst = eq;
            b->fn->ops[c].a = src;
            b->fn->ops[c].b = t;
            b->fn->ops[c].aux = TK_EQ;
            int j = emit(b, IR_JIF, pt->line);
            b->fn->ops[j].a = eq;
            b->fn->ops[j].label = fail_label;
            return;
        } else litreg = emit_load_nil(b, pt->line);
        int eq = alloc_reg(b);
        int c = emit(b, IR_BINOP, pt->line);
        b->fn->ops[c].dst = eq;
        b->fn->ops[c].a = src;
        b->fn->ops[c].b = litreg;
        b->fn->ops[c].aux = TK_EQ;
        int j = emit(b, IR_JIF, pt->line);
        b->fn->ops[j].a = eq;
        b->fn->ops[j].label = fail_label;
        break;
    }
    case PT_WILDCARD:
        break;
    case PT_BINDING: {
        int r = alloc_reg(b);
        int m = emit(b, IR_MOVE, pt->line);
        b->fn->ops[m].dst = r;
        b->fn->ops[m].a = src;
        Decl *d = pt->decl;
        if (!d) {
            d = arena_alloc(b->a, sizeof(Decl));
            memset(d, 0, sizeof(Decl));
            d->kind = DK_VAR;
            d->name = pt->bind;
        }
        bind_reg(b, d, r);
        break;
    }
    case PT_TYPE: {
        int t = alloc_reg(b);
        int is = emit(b, IR_IS, pt->line);
        b->fn->ops[is].dst = t;
        b->fn->ops[is].a = src;
        b->fn->ops[is].name = pt->typ && pt->typ->kind == TX_NAMED ? pt->typ->name : "Any";
        int j = emit(b, IR_JIF, pt->line);
        b->fn->ops[j].a = t;
        b->fn->ops[j].label = fail_label;
        break;
    }
    case PT_ARRAY: {
        int len = alloc_reg(b);
        int lo = emit(b, IR_LEN, pt->line);
        b->fn->ops[lo].dst = len;
        b->fn->ops[lo].a = src;
        int want = emit_load_int(b, pt->elem_count, pt->line);
        int cmp = alloc_reg(b);
        int c = emit(b, IR_BINOP, pt->line);
        b->fn->ops[c].dst = cmp;
        b->fn->ops[c].a = len;
        b->fn->ops[c].b = want;
        b->fn->ops[c].aux = pt->has_rest ? TK_GTE : TK_EQ;
        int j = emit(b, IR_JIF, pt->line);
        b->fn->ops[j].a = cmp;
        b->fn->ops[j].label = fail_label;
        for (int i = 0; i < pt->elem_count; i++) {
            int idx = emit_load_int(b, i, pt->line);
            int el = alloc_reg(b);
            int g = emit(b, IR_INDEX_GET, pt->line);
            b->fn->ops[g].dst = el;
            b->fn->ops[g].a = src;
            b->fn->ops[g].b = idx;
            build_pattern_check(b, pt->elems[i], el, fail_label);
        }
        if (pt->has_rest) {
            int rest = alloc_reg(b);
            int r = emit(b, IR_ARR_REST, pt->line);
            b->fn->ops[r].dst = rest;
            b->fn->ops[r].a = src;
            b->fn->ops[r].aux = pt->elem_count;
            if (pt->rest_bind) {
                Decl *d = pt->decl;
                if (!d) {
                    d = arena_alloc(b->a, sizeof(Decl));
                    memset(d, 0, sizeof(Decl));
                    d->kind = DK_VAR;
                    d->name = pt->rest_bind;
                }
                bind_reg(b, d, rest);
            }
        }
        break;
    }
    }
}

/* ------------------------------------------------------------------ */
/* Match.                                                              */
/* ------------------------------------------------------------------ */
static int build_match(Builder *b, Expr *e) {
    int subject = build_expr(b, e->as.match.subject);
    int result = alloc_reg(b);
    int end = new_label(b);

    for (int i = 0; i < e->as.match.arm_count; i++) {
        MatchArm *arm = &e->as.match.arms[i];
        int next = new_label(b);
        int saved;
        enter_scope(b, &saved);
        /* or-patterns: each alternative falls through to the next one;
           only the last alternative jumps to the arm-fail label */
        for (int j = 0; j < arm->pattern_count; j++) {
            int fail = j + 1 < arm->pattern_count ? new_label(b) : next;
            build_pattern_check(b, arm->patterns[j], subject, fail);
            if (j + 1 < arm->pattern_count) {
                int lc = emit(b, IR_LABEL, arm->line);
                b->fn->ops[lc].label = fail;
            }
        }
        if (arm->guard) {
            int g = build_expr(b, arm->guard);
            int j = emit(b, IR_JIF, arm->line);
            b->fn->ops[j].a = g;
            b->fn->ops[j].label = next;
        }
        int body = build_expr(b, arm->body);
        int m = emit(b, IR_MOVE, arm->line);
        b->fn->ops[m].dst = result;
        b->fn->ops[m].a = body;
        exit_scope(b, saved);
        int jmp = emit(b, IR_JUMP, arm->line);
        b->fn->ops[jmp].label = end;
        int l = emit(b, IR_LABEL, arm->line);
        b->fn->ops[l].label = next;
    }

    int msg = emit_load_str(b, "no match arm matched the value", e->line);
    int th = emit(b, IR_THROW, e->line);
    b->fn->ops[th].a = msg;

    int l = emit(b, IR_LABEL, e->line);
    b->fn->ops[l].label = end;
    return result;
}

/* ------------------------------------------------------------------ */
/* Lambdas and named functions.                                        */
/* ------------------------------------------------------------------ */
static IrFunc *build_lambda_func(Builder *parent, Expr *e) {
    IrFunc *fn = arena_alloc(parent->a, sizeof(IrFunc));
    memset(fn, 0, sizeof(IrFunc));
    fn->name = "<lambda>";
    fn->is_async = false;
    fn->is_method = false;
    fn->nparams = e->as.lambda.param_count;

    Builder lb;
    memset(&lb, 0, sizeof(lb));
    lb.a = parent->a;
    lb.errs = parent->errs;
    lb.file = parent->file;
    lb.parent = parent;
    lb.fn = fn;
    lb.next_reg = 1;

    for (int i = 0; i < e->as.lambda.param_count; i++) {
        Param *p = &e->as.lambda.params[i];
        if (!p->decl) {
            p->decl = arena_alloc(parent->a, sizeof(Decl));
            memset(p->decl, 0, sizeof(Decl));
            p->decl->kind = DK_PARAM;
            p->decl->name = p->name;
        }
        bind_reg(&lb, p->decl, 1 + i);
    }
    lb.next_reg = 1 + e->as.lambda.param_count;
    if (lb.next_reg > lb.max_reg) lb.max_reg = lb.next_reg;

    int retreg;
    if (e->as.lambda.is_block) {
        Expr *blk = e->as.lambda.body;
        int saved;
        enter_scope(&lb, &saved);
        int last = -1;
        for (int i = 0; i < blk->as.block.count; i++) {
            Stmt *st = blk->as.block.stmts[i];
            if (st->kind == ST_EXPR && i == blk->as.block.count - 1)
                last = build_expr(&lb, st->as.expr.e);
            else
                build_stmt(&lb, st);
        }
        exit_scope(&lb, saved);
        retreg = last >= 0 ? last : emit_load_nil(&lb, e->line);
    } else {
        retreg = build_expr(&lb, e->as.lambda.body);
    }
    int r = emit(&lb, IR_RETURN, e->line);
    lb.fn->ops[r].a = retreg;
    fn->nregs = lb.max_reg + 16;
    mod_push_func(fn);
    return fn;
    (void)0;
}

static IrFunc *build_function(Builder *parent, FnDecl *fn, bool is_method,
                              const char *name, Stmt *body) {
    Arena *a = parent ? parent->a : g_mod->prog ? NULL : NULL;
    /* the module builder always provides the arena via parent; module
       level functions are built with parent = module builder */
    (void)a;

    IrFunc *f = arena_alloc(parent->a, sizeof(IrFunc));
    memset(f, 0, sizeof(IrFunc));
    f->name = name ? name : (fn ? fn->name : "<fn>");
    f->is_async = fn ? fn->is_async : false;
    f->is_method = is_method;
    f->nparams = (fn ? fn->param_count : 0) + (is_method ? 1 : 0);
    f->src = fn;

    Builder fb;
    memset(&fb, 0, sizeof(fb));
    fb.a = parent->a;
    fb.errs = parent->errs;
    fb.file = parent->file;
    fb.parent = parent;
    fb.fn = f;
    fb.next_reg = 1;

    if (is_method) {
        Decl *selfd = arena_alloc(parent->a, sizeof(Decl));
        memset(selfd, 0, sizeof(Decl));
        selfd->kind = DK_VAR;
        selfd->name = "self";
        bind_reg(&fb, selfd, 0);
    }
    if (fn)
        for (int i = 0; i < fn->param_count; i++) {
            Param *p = &fn->params[i];
            if (!p->decl) {
                p->decl = arena_alloc(parent->a, sizeof(Decl));
                memset(p->decl, 0, sizeof(Decl));
                p->decl->kind = DK_PARAM;
                p->decl->name = p->name;
            }
            bind_reg(&fb, p->decl, 1 + i);
        }
    /* locals must never collide with the parameter slots */
    fb.next_reg = 1 + fn->param_count + (is_method ? 1 : 0);
    if (fb.next_reg > fb.max_reg) fb.max_reg = fb.next_reg;

    int saved;
    enter_scope(&fb, &saved);
    if (body && body->kind == ST_BLOCK)
        for (int i = 0; i < body->as.block.count; i++)
            build_stmt(&fb, body->as.block.stmts[i]);
    exit_scope(&fb, saved);

    int nilreg = emit_load_nil(&fb, body ? body->line : 0);
    int r = emit(&fb, IR_RETURN, body ? body->line : 0);
    fb.fn->ops[r].a = nilreg;
    f->nregs = fb.max_reg + 16;
    mod_push_func(f);
    return f;
}

static int build_lambda(Builder *b, Expr *e) {
    IrFunc *fn = build_lambda_func(b, e);
    int dst = alloc_reg(b);
    int op = emit(b, IR_CLOSURE, e->line);
    b->fn->ops[op].dst = dst;
    b->fn->ops[op].fn = fn;
    return dst;
}

/* ------------------------------------------------------------------ */
/* Statements.                                                         */
/* ------------------------------------------------------------------ */
static void build_block_stmts(Builder *b, Stmt *block) {
    int saved;
    enter_scope(b, &saved);
    for (int i = 0; i < block->as.block.count; i++)
        build_stmt(b, block->as.block.stmts[i]);
    exit_scope(b, saved);
}

static void build_stmt(Builder *b, Stmt *st) {
    switch (st->kind) {
    case ST_LET: {
        Decl *d = st->as.let.decl;
        if (!d) break;
        bool is_global = d->owner == NULL;
        if (is_global) {
            int v = build_expr(b, st->as.let.init);
            int s = emit(b, IR_SET_GLOBAL, st->line);
            b->fn->ops[s].name = st->as.let.name;
            b->fn->ops[s].dst = v;
        } else {
            int reg = alloc_reg(b);
            bind_reg(b, d, reg);
            int v = build_expr(b, st->as.let.init);
            int m = emit(b, IR_MOVE, st->line);
            b->fn->ops[m].dst = reg;
            b->fn->ops[m].a = v;
        }
        break;
    }
    case ST_EXPR:
        build_expr(b, st->as.expr.e);
        break;
    case ST_BLOCK:
        build_block_stmts(b, st);
        break;
    case ST_IF: {
        int cond = build_expr(b, st->as.if_s.cond);
        int else_l = new_label(b);
        int end_l = new_label(b);
        int j = emit(b, IR_JIF, st->line);
        b->fn->ops[j].a = cond;
        b->fn->ops[j].label = else_l;
        build_block_stmts(b, st->as.if_s.then_b);
        int jl = emit(b, IR_JUMP, st->line);
        b->fn->ops[jl].label = end_l;
        int lb = emit(b, IR_LABEL, st->line);
        b->fn->ops[lb].label = else_l;
        if (st->as.if_s.else_b) {
            if (st->as.if_s.else_b->kind == ST_BLOCK) build_block_stmts(b, st->as.if_s.else_b);
            else build_stmt(b, st->as.if_s.else_b);
        }
        int lb2 = emit(b, IR_LABEL, st->line);
        b->fn->ops[lb2].label = end_l;
        break;
    }
    case ST_WHILE: {
        int cond_l = new_label(b);
        int end_l = new_label(b);
        LoopCtx ctx = { end_l, cond_l, b->loop };
        b->loop = &ctx;
        int l = emit(b, IR_LABEL, st->line);
        b->fn->ops[l].label = cond_l;
        int cond = build_expr(b, st->as.while_s.cond);
        int j = emit(b, IR_JIF, st->line);
        b->fn->ops[j].a = cond;
        b->fn->ops[j].label = end_l;
        build_block_stmts(b, st->as.while_s.body);
        int jl = emit(b, IR_JUMP, st->line);
        b->fn->ops[jl].label = cond_l;
        int le = emit(b, IR_LABEL, st->line);
        b->fn->ops[le].label = end_l;
        b->loop = ctx.prev;
        break;
    }
    case ST_LOOP: {
        int start_l = new_label(b);
        int end_l = new_label(b);
        LoopCtx ctx = { end_l, start_l, b->loop };
        b->loop = &ctx;
        int l = emit(b, IR_LABEL, st->line);
        b->fn->ops[l].label = start_l;
        build_block_stmts(b, st->as.loop_s.body);
        int jl = emit(b, IR_JUMP, st->line);
        b->fn->ops[jl].label = start_l;
        int le = emit(b, IR_LABEL, st->line);
        b->fn->ops[le].label = end_l;
        b->loop = ctx.prev;
        break;
    }
    case ST_FOR: {
        int src = build_expr(b, st->as.for_s.iter);
        int iter = alloc_reg(b);
        int fi = emit(b, IR_FOR_INIT, st->line);
        b->fn->ops[fi].dst = iter;
        b->fn->ops[fi].a = src;
        int next_l = new_label(b);
        int body_l = new_label(b);
        int end_l = new_label(b);
        int ln = emit(b, IR_LABEL, st->line);
        b->fn->ops[ln].label = next_l;
        int fn2 = emit(b, IR_FOR_NEXT, st->line);
        b->fn->ops[fn2].a = iter;
        b->fn->ops[fn2].dst = alloc_reg(b); /* loop variable slot */
        b->fn->ops[fn2].label = body_l;
        b->fn->ops[fn2].aux = end_l;
        bind_reg(b, st->as.for_s.decl, b->fn->ops[fn2].dst);
        LoopCtx ctx = { end_l, next_l, b->loop };
        b->loop = &ctx;
        int lb = emit(b, IR_LABEL, st->line);
        b->fn->ops[lb].label = body_l;
        build_block_stmts(b, st->as.for_s.body);
        int jl = emit(b, IR_JUMP, st->line);
        b->fn->ops[jl].label = next_l;
        int le = emit(b, IR_LABEL, st->line);
        b->fn->ops[le].label = end_l;
        b->loop = ctx.prev;
        break;
    }
    case ST_BREAK: {
        if (!b->loop) { err_add(b->errs, b->file, st->line, 0, "internal: break outside loop"); break; }
        int op = emit(b, IR_BREAK_OP, st->line);
        b->fn->ops[op].label = b->loop->break_label;
        break;
    }
    case ST_CONTINUE: {
        if (!b->loop) { err_add(b->errs, b->file, st->line, 0, "internal: continue outside loop"); break; }
        int op = emit(b, IR_CONTINUE_OP, st->line);
        b->fn->ops[op].label = b->loop->continue_label;
        break;
    }
    case ST_RETURN: {
        int v = st->as.return_s.e ? build_expr(b, st->as.return_s.e) : emit_load_nil(b, st->line);
        int r = emit(b, IR_RETURN, st->line);
        b->fn->ops[r].a = v;
        break;
    }
    case ST_THROW: {
        int v = build_expr(b, st->as.throw_s.e);
        int t = emit(b, IR_THROW, st->line);
        b->fn->ops[t].a = v;
        break;
    }
    case ST_TRY: {
        Stmt *finally_b = st->as.try_s.finally_b;
        bool has_catches = st->as.try_s.catch_count > 0;

        int fin_l = -1, catch_l = -1, done_l = -1;
        int errreg = -1;
        if (finally_b) {
            fin_l = new_label(b);
            int te = emit(b, IR_TRY_ENTER, st->line);
            b->fn->ops[te].label = fin_l;
            b->fn->ops[te].aux = IR_TRY_FINALLY;
        }
        if (has_catches) {
            catch_l = new_label(b);
            done_l = new_label(b);
            errreg = alloc_reg(b);
            int te = emit(b, IR_TRY_ENTER, st->line);
            b->fn->ops[te].label = catch_l;
            b->fn->ops[te].aux = IR_TRY_CATCH;
            b->fn->ops[te].dst = errreg; /* VM stores the caught value here */
        }
        build_block_stmts(b, st->as.try_s.body);
        if (has_catches) {
            emit(b, IR_TRY_EXIT, st->line);
            int jl = emit(b, IR_JUMP, st->line);
            b->fn->ops[jl].label = finally_b ? fin_l : done_l;
            int lc = emit(b, IR_LABEL, st->line);
            b->fn->ops[lc].label = catch_l;

            for (int ci = 0; ci < st->as.try_s.catch_count; ci++) {
                CatchClause *cc = &st->as.try_s.catches[ci];
                int next_catch = new_label(b);
                int saved;
                enter_scope(b, &saved);
                if (cc->typ) {
                    int t = alloc_reg(b);
                    int is = emit(b, IR_IS, cc->line);
                    b->fn->ops[is].dst = t;
                    b->fn->ops[is].a = errreg;
                    b->fn->ops[is].name = cc->typ->kind == TX_NAMED ? cc->typ->name : "Any";
                    int j = emit(b, IR_JIF, cc->line);
                    b->fn->ops[j].a = t;
                    b->fn->ops[j].label = next_catch;
                }
                if (cc->var) {
                    int vr = alloc_reg(b);
                    int m = emit(b, IR_MOVE, cc->line);
                    b->fn->ops[m].dst = vr;
                    b->fn->ops[m].a = errreg;
                    Decl *d = cc->decl;
                    if (!d) {
                        d = arena_alloc(b->a, sizeof(Decl));
                        memset(d, 0, sizeof(Decl));
                        d->kind = DK_VAR;
                        d->name = cc->var;
                    }
                    bind_reg(b, d, vr);
                }
                build_block_stmts(b, cc->block);
                exit_scope(b, saved);
                int jl = emit(b, IR_JUMP, cc->line);
                b->fn->ops[jl].label = finally_b ? fin_l : done_l;
                int ln = emit(b, IR_LABEL, cc->line);
                b->fn->ops[ln].label = next_catch;
            }
            /* no clause matched: rethrow the pending exception */
            int th = emit(b, IR_THROW, st->line);
            b->fn->ops[th].a = -1;
            b->fn->ops[th].aux = 1; /* rethrow marker */
        }
        if (finally_b) {
            emit(b, IR_TRY_EXIT, st->line);
            int jl = emit(b, IR_JUMP, st->line);
            b->fn->ops[jl].label = done_l;
            int lf = emit(b, IR_LABEL, st->line);
            b->fn->ops[lf].label = fin_l;
            build_block_stmts(b, finally_b);
            emit(b, IR_FINALLY_RESUME, st->line);
        }
        if (done_l >= 0) {
            int ld = emit(b, IR_LABEL, st->line);
            b->fn->ops[ld].label = done_l;
        }
        break;
    }
    case ST_FN: {
        FnDecl *fn = st->as.fn_s.fn;
        IrFunc *f = build_function(b, fn, false, fn->name, fn->body);
        int reg = alloc_reg(b);
        int c = emit(b, IR_CLOSURE, st->line);
        b->fn->ops[c].dst = reg;
        b->fn->ops[c].fn = f;
        if (b->parent == NULL) {
            /* module-level function: expose as a global */
            int s = emit(b, IR_SET_GLOBAL, st->line);
            b->fn->ops[s].name = fn->name;
            b->fn->ops[s].dst = reg;
        } else if (fn->decl) {
            bind_reg(b, fn->decl, reg);
        }
        break;
    }
    case ST_CLASS: {
        ClassDecl *cls = st->as.class_s.cls;
        for (int i = 0; i < cls->method_count; i++)
            build_function(b, cls->methods[i], true, cls->methods[i]->name, cls->methods[i]->body);
        /* field default expressions become hidden functions */
        for (int i = 0; i < cls->field_count; i++) {
            if (cls->fields[i].default_expr) {
                /* synthesize a fn returning the default */
                FnDecl synth;
                memset(&synth, 0, sizeof(synth));
                synth.name = cls->fields[i].name;
                Stmt blk;
                memset(&blk, 0, sizeof(blk));
                blk.kind = ST_BLOCK;
                Stmt *ex = arena_alloc(b->a, sizeof(Stmt));
                ex->kind = ST_EXPR;
                ex->as.expr.e = cls->fields[i].default_expr;
                Stmt **items = arena_alloc(b->a, sizeof(Stmt *));
                items[0] = ex;
                blk.as.block.stmts = items;
                blk.as.block.count = 1;
                synth.body = &blk;
                IrFunc *f = build_function(b, &synth, false, "<default>", &blk);
                cls->fields[i].decl->index = f->id; /* codegen reads fn id */
            }
        }
        int dst = alloc_reg(b);
        int op = emit(b, IR_CLASS_DEF, st->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].cls = cls;
        int s = emit(b, IR_SET_GLOBAL, st->line);
        b->fn->ops[s].name = cls->name;
        b->fn->ops[s].dst = dst;
        break;
    }
    case ST_STRUCT: {
        StructDecl *st2 = st->as.struct_s.st;
        for (int i = 0; i < st2->field_count; i++) {
            if (st2->fields[i].default_expr) {
                FnDecl synth;
                memset(&synth, 0, sizeof(synth));
                synth.name = st2->fields[i].name;
                Stmt blk;
                memset(&blk, 0, sizeof(blk));
                blk.kind = ST_BLOCK;
                Stmt *ex = arena_alloc(b->a, sizeof(Stmt));
                ex->kind = ST_EXPR;
                ex->as.expr.e = st2->fields[i].default_expr;
                Stmt **items = arena_alloc(b->a, sizeof(Stmt *));
                items[0] = ex;
                blk.as.block.stmts = items;
                blk.as.block.count = 1;
                synth.body = &blk;
                IrFunc *f = build_function(b, &synth, false, "<default>", &blk);
                st2->fields[i].decl->index = f->id;
            }
        }
        int dst = alloc_reg(b);
        int op = emit(b, IR_CLASS_DEF, st->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].st = st2;
        b->fn->ops[op].flag = true;
        int s = emit(b, IR_SET_GLOBAL, st->line);
        b->fn->ops[s].name = st2->name;
        b->fn->ops[s].dst = dst;
        break;
    }
    case ST_IMPORT: {
        int dst = alloc_reg(b);
        int op = emit(b, IR_IMPORT, st->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].name = st->as.import.module;
        if (st->as.import.from_style) {
            /* `from mod import a, b` binds each name */
            for (int i = 0; i < st->as.import.name_count; i++) {
                int mreg = alloc_reg(b);
                int ld = emit(b, IR_LOAD_GLOBAL, st->line);
                b->fn->ops[ld].dst = mreg;
                b->fn->ops[ld].name = st->as.import.module;
                int g = alloc_reg(b);
                int pg = emit(b, IR_PROP_GET, st->line);
                b->fn->ops[pg].dst = g;
                b->fn->ops[pg].a = mreg;
                b->fn->ops[pg].name = st->as.import.names[i];
                int s = emit(b, IR_SET_GLOBAL, st->line);
                b->fn->ops[s].name = st->as.import.names[i];
                b->fn->ops[s].dst = g;
            }
        } else {
            int s = emit(b, IR_SET_GLOBAL, st->line);
            b->fn->ops[s].name = st->as.import.module;
            b->fn->ops[s].dst = dst;
        }
        break;
    }
    case ST_EMPTY:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Expressions.                                                        */
/* ------------------------------------------------------------------ */
static int build_expr(Builder *b, Expr *e) {
    switch (e->kind) {
    case EX_INT: return emit_load_int(b, e->as.int_lit.v, e->line);
    case EX_FLOAT: return emit_load_float(b, e->as.float_lit.v, e->line);
    case EX_STRING: return emit_load_str(b, e->as.str_lit.raw, e->line);
    case EX_BOOL: return emit_load_int(b, e->as.bool_lit.v ? 1 : 0, e->line);
    case EX_NIL: return emit_load_nil(b, e->line);

    case EX_INTERP: {
        if (e->as.interp.count == 0) return emit_load_str(b, "", e->line);
        int acc = -1;
        for (int i = 0; i < e->as.interp.count; i++) {
            Expr *part = e->as.interp.parts[i];
            int r;
            if (part->kind == EX_STRING) {
                r = emit_load_str(b, part->as.str_lit.raw, part->line);
            } else {
                int v = build_expr(b, part);
                r = alloc_reg(b);
                int s = emit(b, IR_STR, part->line);
                b->fn->ops[s].dst = r;
                b->fn->ops[s].a = v;
            }
            if (acc < 0) acc = r;
            else {
                int t = alloc_reg(b);
                int c = emit(b, IR_BINOP, e->line);
                b->fn->ops[c].dst = t;
                b->fn->ops[c].a = acc;
                b->fn->ops[c].b = r;
                b->fn->ops[c].aux = TK_PLUS;
                acc = t;
            }
        }
        return acc;
    }

    case EX_IDENT: return build_ident(b, e);
    case EX_SELF: return 0; /* slot 0 */

    case EX_BINARY: {
        int l = build_expr(b, e->as.bin.l);
        int r = build_expr(b, e->as.bin.r);
        int dst = alloc_reg(b);
        int op = emit(b, IR_BINOP, e->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].a = l;
        b->fn->ops[op].b = r;
        b->fn->ops[op].aux = e->as.bin.op;
        return dst;
    }

    case EX_LOGICAL: {
        int l = build_expr(b, e->as.logic.l);
        int dst = alloc_reg(b);
        int end = new_label(b);
        if (e->as.logic.op == TK_ANDAND) {
            int set_false = new_label(b);
            int j = emit(b, IR_JIF, e->line); /* l falsey -> result = l */
            b->fn->ops[j].a = l;
            b->fn->ops[j].label = set_false;
            int r = build_expr(b, e->as.logic.r);
            int m = emit(b, IR_MOVE, e->line);
            b->fn->ops[m].dst = dst;
            b->fn->ops[m].a = r;
            int jl = emit(b, IR_JUMP, e->line);
            b->fn->ops[jl].label = end;
            int lf = emit(b, IR_LABEL, e->line);
            b->fn->ops[lf].label = set_false;
            int m2 = emit(b, IR_MOVE, e->line);
            b->fn->ops[m2].dst = dst;
            b->fn->ops[m2].a = l;
        } else {
            int notreg = alloc_reg(b);
            int u = emit(b, IR_UNOP, e->line);
            b->fn->ops[u].dst = notreg;
            b->fn->ops[u].a = l;
            b->fn->ops[u].aux = TK_BANG;
            int set_r = new_label(b);
            int j = emit(b, IR_JIF, e->line); /* l falsey -> result = r */
            b->fn->ops[j].a = notreg;
            b->fn->ops[j].label = set_r;
            int m = emit(b, IR_MOVE, e->line);
            b->fn->ops[m].dst = dst;
            b->fn->ops[m].a = l;
            int jl = emit(b, IR_JUMP, e->line);
            b->fn->ops[jl].label = end;
            int lr = emit(b, IR_LABEL, e->line);
            b->fn->ops[lr].label = set_r;
            int r = build_expr(b, e->as.logic.r);
            int m2 = emit(b, IR_MOVE, e->line);
            b->fn->ops[m2].dst = dst;
            b->fn->ops[m2].a = r;
        }
        int lb = emit(b, IR_LABEL, e->line);
        b->fn->ops[lb].label = end;
        return dst;
    }

    case EX_UNARY: {
        int v = build_expr(b, e->as.un.e);
        int dst = alloc_reg(b);
        int op = emit(b, IR_UNOP, e->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].a = v;
        b->fn->ops[op].aux = e->as.un.op;
        return dst;
    }

    case EX_ASSIGN: return build_assign(b, e);

    case EX_INDEX: {
        int obj = build_expr(b, e->as.index.obj);
        int idx = build_expr(b, e->as.index.idx);
        int dst = alloc_reg(b);
        int op = emit(b, IR_INDEX_GET, e->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].a = obj;
        b->fn->ops[op].b = idx;
        return dst;
    }

    case EX_MEMBER: {
        int obj = build_expr(b, e->as.member.obj);
        int dst = alloc_reg(b);
        int op = emit(b, IR_PROP_GET, e->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].a = obj;
        b->fn->ops[op].name = e->as.member.name;
        return dst;
    }

    case EX_CALL: return build_call(b, e);

    case EX_NEW: {
        int dst = alloc_reg(b);
        int n = e->as.new.arg_count;
        int *regs = arena_alloc(b->a, sizeof(int) * (size_t)(n ? n : 1));
        for (int i = 0; i < n; i++) regs[i] = build_expr(b, e->as.new.args[i]);
        int op = emit(b, IR_NEW_INSTANCE, e->line);
        b->fn->ops[op].dst = dst;
        if (e->as.new.decl && e->as.new.decl->kind == DK_STRUCT) {
            b->fn->ops[op].st = (StructDecl *)e->as.new.decl->owner;
            b->fn->ops[op].flag = true;
        } else {
            b->fn->ops[op].cls = (ClassDecl *)(e->as.new.decl ? e->as.new.decl->owner : NULL);
        }
        b->fn->ops[op].args = regs;
        b->fn->ops[op].arg_count = n;
        return dst;
    }

    case EX_ARRAY: {
        int dst = alloc_reg(b);
        int n = e->as.array.count;
        int *regs = arena_alloc(b->a, sizeof(int) * (size_t)(n ? n : 1));
        for (int i = 0; i < n; i++) regs[i] = build_expr(b, e->as.array.elems[i]);
        int op = emit(b, IR_NEW_ARRAY, e->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].args = regs;
        b->fn->ops[op].arg_count = n;
        return dst;
    }

    case EX_MAP: {
        int dst = alloc_reg(b);
        int n = e->as.map.count;
        const char **keys = arena_alloc(b->a, sizeof(char *) * (size_t)(n ? n : 1));
        int *vals = arena_alloc(b->a, sizeof(int) * (size_t)(n ? n : 1));
        for (int i = 0; i < n; i++) {
            keys[i] = e->as.map.pairs[i].key;
            vals[i] = build_expr(b, e->as.map.pairs[i].val);
        }
        int op = emit(b, IR_NEW_MAP, e->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].args = vals;
        b->fn->ops[op].upvals = (IrUpval *)keys;
        b->fn->ops[op].arg_count = n;
        return dst;
    }

    case EX_RANGE: {
        int lo = build_expr(b, e->as.range.lo);
        int hi = build_expr(b, e->as.range.hi);
        int dst = alloc_reg(b);
        int op = emit(b, IR_RANGE, e->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].a = lo;
        b->fn->ops[op].b = hi;
        b->fn->ops[op].flag = e->as.range.inclusive;
        return dst;
    }

    case EX_LAMBDA: return build_lambda(b, e);

    case EX_IF: {
        int cond = build_expr(b, e->as.if_expr.cond);
        int dst = alloc_reg(b);
        int else_l = new_label(b);
        int end_l = new_label(b);
        int j = emit(b, IR_JIF, e->line);
        b->fn->ops[j].a = cond;
        b->fn->ops[j].label = else_l;
        int then_v = e->as.if_expr.then_b ? build_expr(b, NULL) : 0;
        (void)then_v;
        /* then branch: block stmts via EX_BLOCK semantics */
        int tv;
        {
            Stmt *blk = e->as.if_expr.then_b;
            int saved;
            enter_scope(b, &saved);
            int last = -1;
            if (blk->kind == ST_BLOCK)
                for (int i = 0; i < blk->as.block.count; i++) {
                    Stmt *s2 = blk->as.block.stmts[i];
                    if (s2->kind == ST_EXPR && i == blk->as.block.count - 1)
                        last = build_expr(b, s2->as.expr.e);
                    else build_stmt(b, s2);
                }
            exit_scope(b, saved);
            tv = last >= 0 ? last : emit_load_nil(b, e->line);
        }
        int m = emit(b, IR_MOVE, e->line);
        b->fn->ops[m].dst = dst;
        b->fn->ops[m].a = tv;
        int jl = emit(b, IR_JUMP, e->line);
        b->fn->ops[jl].label = end_l;
        int lb = emit(b, IR_LABEL, e->line);
        b->fn->ops[lb].label = else_l;
        int ev;
        if (e->as.if_expr.else_b) {
            Stmt *blk = e->as.if_expr.else_b;
            if (blk->kind == ST_BLOCK) {
                int saved;
                enter_scope(b, &saved);
                int last = -1;
                for (int i = 0; i < blk->as.block.count; i++) {
                    Stmt *s2 = blk->as.block.stmts[i];
                    if (s2->kind == ST_EXPR && i == blk->as.block.count - 1)
                        last = build_expr(b, s2->as.expr.e);
                    else build_stmt(b, s2);
                }
                exit_scope(b, saved);
                ev = last >= 0 ? last : emit_load_nil(b, e->line);
            } else {
                ev = build_expr(b, NULL);
                (void)ev;
                ev = emit_load_nil(b, e->line);
            }
        } else ev = emit_load_nil(b, e->line);
        int m2 = emit(b, IR_MOVE, e->line);
        b->fn->ops[m2].dst = dst;
        b->fn->ops[m2].a = ev;
        int lb2 = emit(b, IR_LABEL, e->line);
        b->fn->ops[lb2].label = end_l;
        return dst;
    }

    case EX_MATCH: return build_match(b, e);

    case EX_IS: {
        int v = build_expr(b, e->as.is.e);
        int dst = alloc_reg(b);
        int op = emit(b, IR_IS, e->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].a = v;
        b->fn->ops[op].name = e->as.is.typ && e->as.is.typ->kind == TX_NAMED ? e->as.is.typ->name : "Any";
        return dst;
    }

    case EX_AS: {
        int v = build_expr(b, e->as.as.e);
        int dst = alloc_reg(b);
        int op = emit(b, IR_CAST, e->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].a = v;
        b->fn->ops[op].name = e->as.as.typ && e->as.as.typ->kind == TX_NAMED ? e->as.as.typ->name : "Any";
        return dst;
    }

    case EX_SUPER: {
        int dst = alloc_reg(b);
        int n = e->as.super.arg_count;
        int *regs = arena_alloc(b->a, sizeof(int) * (size_t)(n ? n : 1));
        for (int i = 0; i < n; i++) regs[i] = build_expr(b, e->as.super.args[i]);
        if (e->as.super.is_init) {
            int op = emit(b, IR_SUPER_INIT, e->line);
            b->fn->ops[op].dst = dst;
            b->fn->ops[op].name = "init";
            b->fn->ops[op].args = regs;
            b->fn->ops[op].arg_count = n;
        } else {
            int op = emit(b, IR_CALL_SUPER, e->line);
            b->fn->ops[op].dst = dst;
            b->fn->ops[op].name = e->as.super.name;
            b->fn->ops[op].args = regs;
            b->fn->ops[op].arg_count = n;
        }
        return dst;
    }

    case EX_AWAIT: {
        int v = build_expr(b, e->as.await.e);
        int dst = alloc_reg(b);
        int op = emit(b, IR_AWAIT, e->line);
        b->fn->ops[op].dst = dst;
        b->fn->ops[op].a = v;
        return dst;
    }

    case EX_BLOCK: {
        int saved;
        enter_scope(b, &saved);
        int last = -1;
        for (int i = 0; i < e->as.block.count; i++) {
            Stmt *st = e->as.block.stmts[i];
            if (st->kind == ST_EXPR && i == e->as.block.count - 1)
                last = build_expr(b, st->as.expr.e);
            else build_stmt(b, st);
        }
        exit_scope(b, saved);
        return last >= 0 ? last : emit_load_nil(b, e->line);
    }
    }
    err_add(b->errs, b->file, e->line, 0, "internal: cannot build expression kind %d", (int)e->kind);
    return emit_load_nil(b, e->line);
}

/* ------------------------------------------------------------------ */
/* Module entry.                                                       */
/* ------------------------------------------------------------------ */
IrModule *ir_build(Program *prog, Arena *a, Errors *errs) {
    g_mod = arena_alloc(a, sizeof(IrModule));
    g_mod->funcs = NULL;
    g_mod->count = 0;
    g_mod->cap = 0;
    g_mod->prog = prog;

    IrFunc *init = arena_alloc(a, sizeof(IrFunc));
    memset(init, 0, sizeof(IrFunc));
    init->name = "<module>";
    init->nparams = 0;

    Builder mb;
    memset(&mb, 0, sizeof(mb));
    mb.a = a;
    mb.errs = errs;
    mb.file = prog->file;
    mb.fn = init;
    mb.next_reg = 1;

    for (int i = 0; i < prog->count; i++)
        build_stmt(&mb, prog->items[i]);

    int nilreg = emit_load_nil(&mb, 0);
    int r = emit(&mb, IR_RETURN, 0);
    mb.fn->ops[r].a = nilreg;
    init->nregs = mb.max_reg + 16;
    mod_push_func(init);
    /* funcs[0] must be the module init */
    if (g_mod->funcs[0] != init) {
        for (int i = 0; i < g_mod->count; i++)
            if (g_mod->funcs[i] == init) {
                g_mod->funcs[i] = g_mod->funcs[0];
                g_mod->funcs[0] = init;
                g_mod->funcs[0]->id = 0;
                g_mod->funcs[i]->id = i;
            }
    }
    return g_mod;
}

/* ------------------------------------------------------------------ */
/* Debug dump.                                                         */
/* ------------------------------------------------------------------ */
static const char *ir_op_name(IrKind k) {
    switch (k) {
    case IR_LABEL: return "label";
    case IR_LOAD_CONST: return "load_const";
    case IR_LOAD_GLOBAL: return "load_global";
    case IR_SET_GLOBAL: return "set_global";
    case IR_MOVE: return "move";
    case IR_BINOP: return "binop";
    case IR_UNOP: return "unop";
    case IR_LEN: return "len";
    case IR_JUMP: return "jump";
    case IR_JIF: return "jif";
    case IR_CALL: return "call";
    case IR_CALL_METHOD: return "call_method";
    case IR_CALL_SUPER: return "call_super";
    case IR_SUPER_INIT: return "super_init";
    case IR_RETURN: return "return";
    case IR_CLOSURE: return "closure";
    case IR_LOAD_UPVAL: return "load_upval";
    case IR_STORE_UPVAL: return "store_upval";
    case IR_CLOSE_UPVAL: return "close_upval";
    case IR_NEW_ARRAY: return "new_array";
    case IR_NEW_MAP: return "new_map";
    case IR_INDEX_GET: return "index_get";
    case IR_INDEX_SET: return "index_set";
    case IR_PROP_GET: return "prop_get";
    case IR_PROP_SET: return "prop_set";
    case IR_NEW_INSTANCE: return "new_instance";
    case IR_CLASS_DEF: return "class_def";
    case IR_RANGE: return "range";
    case IR_THROW: return "throw";
    case IR_TRY_ENTER: return "try_enter";
    case IR_TRY_EXIT: return "try_exit";
    case IR_FINALLY_RESUME: return "finally_resume";
    case IR_BREAK_OP: return "break";
    case IR_CONTINUE_OP: return "continue";
    case IR_FOR_INIT: return "for_init";
    case IR_FOR_NEXT: return "for_next";
    case IR_STR: return "str";
    case IR_IS: return "is";
    case IR_CAST: return "cast";
    case IR_ARR_REST: return "arr_rest";
    case IR_ASYNC_CALL: return "async_call";
    case IR_AWAIT: return "await";
    case IR_IMPORT: return "import";
    case IR_NOP: return "nop";
    }
    return "?";
}

void ir_dump(const IrModule *m, FILE *out) {
    for (int i = 0; i < m->count; i++) {
        IrFunc *f = m->funcs[i];
        fprintf(out, "== fn %s (%d params%s) ==\n", f->name, f->nparams,
                f->is_async ? ", async" : "");
        for (int k = 0; k < f->op_count; k++) {
            IrOp *op = &f->ops[k];
            fprintf(out, "  %-13s", ir_op_name(op->kind));
            if (op->kind == IR_LABEL) fprintf(out, " L%d", op->label);
            else {
                if (op->dst || op->kind == IR_LOAD_CONST || op->kind == IR_BINOP ||
                    op->kind == IR_UNOP || op->kind == IR_CALL || op->kind == IR_CALL_METHOD)
                    fprintf(out, " r%d", op->dst);
                if (op->a) fprintf(out, " r%d", op->a);
                if (op->b) fprintf(out, " r%d", op->b);
                if (op->name) fprintf(out, " '%s'", op->name);
                if (op->kind == IR_LOAD_CONST && op->sconst) fprintf(out, " \"%s\"", op->sconst);
                else if (op->kind == IR_LOAD_CONST && op->flag) fprintf(out, " %g", op->fconst);
                else if (op->kind == IR_LOAD_CONST && !op->aux) fprintf(out, " %lld", (long long)op->iconst);
                if (op->kind == IR_JUMP || op->kind == IR_JIF || op->kind == IR_TRY_ENTER ||
                    op->kind == IR_FOR_NEXT || op->kind == IR_BREAK_OP || op->kind == IR_CONTINUE_OP)
                    fprintf(out, " L%d", op->label);
            }
            fprintf(out, "\n");
        }
        fprintf(out, "\n");
    }
}
