/*
 * Farx - Semantic analysis and static type checking.
 *
 * The checker annotates every AST expression with an SType, resolves
 * identifiers to Decl records, validates generic instantiations at call
 * sites and enforces the language's strong-static-typing rules with
 * local type inference.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_SEMA_H
#define FARX_SEMA_H

#include "farx.h"
#include "ast/ast.h"

/* ------------------------------------------------------------------ */
/* Types.                                                              */
/* ------------------------------------------------------------------ */
typedef enum {
    TY_INT, TY_FLOAT, TY_STRING, TY_BOOL, TY_VOID, TY_NIL, TY_ANY,
    TY_ARRAY, TY_MAP, TY_RANGE, TY_FUTURE, TY_FN,
    TY_CLASS, TY_STRUCT, TY_MODULE, TY_VAR, TY_ERROR
} TypeKind;

struct SType {
    TypeKind kind;
    SType *elem;               /* array element / fn return / future value */
    SType *key;                /* map key */
    SType **params;            /* fn parameter types */
    int param_count;
    ClassDecl *cls;            /* TY_CLASS */
    StructDecl *st;            /* TY_STRUCT */
    const char *generic_name;  /* TY_VAR */
    bool is_async;
};

/* Type constructors (arena-allocated, memoized for base types). */
SType *ty_int(void);
SType *ty_float(void);
SType *ty_string(void);
SType *ty_bool(void);
SType *ty_void(void);
SType *ty_nil(void);
SType *ty_any(void);
SType *ty_error(void);
SType *ty_array(SType *elem, Arena *a);
SType *ty_map(SType *k, SType *v, Arena *a);
SType *ty_range(Arena *a);
SType *ty_future(SType *v, Arena *a);
SType *ty_fn(SType **params, int n, SType *ret, bool is_async, Arena *a);
SType *ty_class_in(ClassDecl *c, Arena *a);
SType *ty_struct_in(StructDecl *s, Arena *a);
SType *ty_var(const char *name);
SType *ty_module(void);
void ty_set_cache_arena(Arena *a);

/* Is `c` equal to `ancestor` or a (transitive) subclass of it? */
bool sema_class_extends(ClassDecl *c, ClassDecl *ancestor);

/* Structural type equality / assignability. */
bool ty_equal(const SType *a, const SType *b);
bool ty_assignable(const SType *dst, const SType *src);

const char *ty_name(const SType *t, Arena *scratch); /* human readable */

/* ------------------------------------------------------------------ */
/* Module registry: resolved exports of imported modules, used to      */
/* type-check cross-module references and native stdlib modules.       */
/* ------------------------------------------------------------------ */
typedef struct SemaSymbol {
    const char *name;
    SType *ty;
    DeclKind kind;         /* DK_FN, DK_CLASS, DK_STRUCT, DK_VAR, DK_BUILTIN */
    bool is_async;
    void *decl;            /* FnDecl* / ClassDecl* / StructDecl* / Decl* */
    struct SemaSymbol *next;
} SemaSymbol;

typedef struct SemaModule {
    const char *name;
    SemaSymbol *exports;
    struct SemaModule *next;
} SemaModule;

/* ------------------------------------------------------------------ */
/* Public API.                                                         */
/* ------------------------------------------------------------------ */
/* Run semantic analysis over `prog`. Annotations are written into the
   AST (Expr.ty, Decl.ty). `modules` is the registry of already-checked
   imports (may be NULL). Returns false when errors were reported. */
bool sema_run(Program *prog, SemaModule *modules, Arena *a, Errors *errs);

/* Collect the public exports of a checked module (for the registry). */
SemaModule *sema_collect_exports(Program *prog, const char *name, Arena *a);

/* True if a native stdlib module with this name exists. */
bool sema_is_native_module(const char *name);

/* Exports of the built-in native modules (fs, sys, time, json, http, net, math). */
SemaModule *sema_native_module(const char *name, Arena *a);

#endif
