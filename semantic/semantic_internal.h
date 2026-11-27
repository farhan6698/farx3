/*
 * Farx - internal shared definitions for the semantic analyzer.
 * (semantic.c = expressions, semantic_rest.c = statements/classes)
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_SEMA_INTERNAL_H
#define FARX_SEMA_INTERNAL_H

#include "sema.h"

typedef struct Symbol {
    const char *name;
    Decl *decl;
    SType *ty;
    bool is_module_ns;
    SemaModule *module;
    struct Symbol *next;
} Symbol;

typedef struct Scope {
    struct Scope *parent;
    Symbol *head;
    int depth;
} Scope;

typedef struct Sema {
    Arena *a;
    Errors *errs;
    const char *file;
    Scope *scope;         /* current lexical scope */
    Scope *module_scope;  /* module-level symbols */
    FnDecl *cur_fn;
    SType *cur_ret;       /* declared or inferred return type */
    bool cur_ret_seen;
    ClassDecl *cur_class;
    StructDecl *cur_struct;
    bool in_init;
    int loop_depth;
    SemaModule *modules;  /* registry of checked imports */
    SType *expected;      /* expected fn type for lambda inference */
    bool quiet;           /* suppress diagnostics */
} Sema;

/* scopes */
Scope *sm_scope_new(Sema *s, Scope *parent);
Symbol *sm_scope_declare(Sema *s, Scope *sc, const char *name, Decl *d, SType *ty, int line);
Symbol *sm_scope_lookup(Sema *s, const char *name);
void sm_error(Sema *s, int line, int col, const char *fmt, ...);

/* statements */
void sm_check_stmt(Sema *s, Stmt *st);

/* shared scratch arena for type-name formatting */
extern Arena *sm_tn_scratch;
const char *sm_tn(const SType *t);

/* expressions */
SType *sm_check_expr(Sema *s, Expr *e);
SType *sm_block_value(Sema *s, Stmt *block);
SType *sm_resolve_typeexpr(Sema *s, TypeExpr *t);

/* helpers */
SType *sm_method_type_of(Sema *s, FnDecl *m, SType *recv);
void sm_check_class_ctor_args(Sema *s, ClassDecl *c, Expr *call, bool is_new);
void sm_check_struct_ctor_args(Sema *s, StructDecl *st, Expr *call, bool is_new);
SType *sm_infer_fn_ret(Sema *s, FnDecl *fn);
void sm_check_fn_body(Sema *s, FnDecl *fn, ClassDecl *in_class);
SType *sm_sig_to_fn_pub(const char *sig, bool is_async, Arena *a);

#endif
