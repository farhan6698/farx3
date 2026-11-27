/*
 * Farx - Abstract Syntax Tree.
 *
 * Node definitions plus arena constructors and an S-expression dumper
 * used by `farx --dump-ast` and the test suite.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_AST_H
#define FARX_AST_H

#include "farx.h"
#include "lexer/lexer.h"

/* Resolved semantic type lives in semantic/sema.h; the AST only needs
   a forward declaration so expressions can be annotated in place. */
typedef struct SType SType;
typedef struct ClassDecl ClassDecl;
typedef struct StructDecl StructDecl;

/* ------------------------------------------------------------------ */
/* Syntactic type annotations: `Int`, `Array<String>`, `Fn(Int)->Bool` */
/* ------------------------------------------------------------------ */
typedef enum { TX_NAMED, TX_FN } TypeExprKind;

typedef struct Param Param;
typedef struct TypeExpr {
    TypeExprKind kind;
    const char *name;          /* TX_NAMED */
    struct TypeExpr **gen;     /* TX_NAMED generic arguments */
    int gen_count;
    struct TypeExpr **params;  /* TX_FN parameter types */
    int param_count;
    struct TypeExpr *ret;      /* TX_FN return type */
    int line;
} TypeExpr;

/* ------------------------------------------------------------------ */
/* Declarations: one unified record for every named thing so later     */
/* stages (sema, IR, codegen) can link identifiers to their binding.   */
/* ------------------------------------------------------------------ */
typedef enum {
    DK_VAR,     /* let / const local or module-level */
    DK_PARAM,
    DK_FN,
    DK_CLASS,
    DK_STRUCT,
    DK_FIELD,
    DK_BUILTIN  /* native module binding */
} DeclKind;

typedef struct Decl {
    DeclKind kind;
    const char *name;
    TypeExpr *typexpr;      /* annotation, may be NULL */
    int index;              /* assigned by later stages (slot / global id) */
    int depth;              /* lexical scope depth where declared */
    bool captured;          /* referenced from inside a nested function */
    bool is_const;
    bool is_private;
    bool is_async;
    void *ty;               /* SType* */
    void *owner;            /* DeclFn / ClassDecl / StructDecl context */
} Decl;

/* ------------------------------------------------------------------ */
/* Expressions.                                                        */
/* ------------------------------------------------------------------ */
typedef struct Expr Expr;
typedef struct Stmt Stmt;
typedef struct FnDecl FnDecl;

typedef enum {
    EX_INT, EX_FLOAT, EX_STRING, EX_INTERP, EX_BOOL, EX_NIL,
    EX_IDENT, EX_BINARY, EX_UNARY, EX_LOGICAL, EX_ASSIGN,
    EX_INDEX, EX_MEMBER, EX_CALL, EX_NEW,
    EX_ARRAY, EX_MAP, EX_RANGE, EX_LAMBDA, EX_IF, EX_MATCH,
    EX_IS, EX_AS, EX_SELF, EX_SUPER, EX_AWAIT, EX_BLOCK
} ExprKind;

typedef struct { const char *key; Expr *val; } MapPair;
typedef struct MatchArm MatchArm;

typedef struct Pattern {
    enum {
        PT_LITERAL, PT_WILDCARD, PT_BINDING, PT_ARRAY, PT_TYPE
    } kind;
    Expr *literal;          /* PT_LITERAL */
    const char *bind;       /* PT_BINDING */
    struct Pattern **elems; /* PT_ARRAY */
    int elem_count;
    const char *rest_bind;  /* PT_ARRAY trailing ..name, NULL if none */
    bool has_rest;
    TypeExpr *typ;          /* PT_TYPE (`is Class`) */
    void *decl;             /* Decl* created by sema for bindings */
    int line;
} Pattern;

struct MatchArm {
    Pattern **patterns;
    int pattern_count;
    Expr *guard;            /* optional `if expr` */
    Expr *body;             /* expression or EX_BLOCK */
    int line;
};

struct Expr {
    ExprKind kind;
    int line, col;
    SType *ty;              /* semantic analysis annotation */
    union {
        struct { i64 v; } int_lit;
        struct { f64 v; } float_lit;
        struct { const char *raw; int len; bool interpolated; } str_lit;
        struct { Expr **parts; int count; } interp;
        struct { bool v; } bool_lit;
        struct { const char *name; Decl *decl; } ident;
        struct { TokenKind op; Expr *l, *r; } bin;
        struct { TokenKind op; Expr *e; } un;
        struct { TokenKind op; Expr *l, *r; } logic;
        struct { TokenKind op; Expr *target, *value; } assign;
        struct { Expr *obj, *idx; } index;
        struct { Expr *obj; const char *name; Decl *decl; } member;
        struct { Expr *callee; Expr **args; int arg_count; FnDecl *lambda_ctx; } call;
        struct { const char *name; Expr **args; int arg_count; Decl *decl; } new;
        struct { Expr **elems; int count; } array;
        struct { MapPair *pairs; int count; } map;
        struct { Expr *lo, *hi; bool inclusive; } range;
        struct { Param *params; int param_count; Expr *body; bool is_block; } lambda;
        struct { Expr *cond; Stmt *then_b; Stmt *else_b; } if_expr;
        struct { Expr *subject; MatchArm *arms; int arm_count; } match;
        struct { Expr *e; TypeExpr *typ; } is;
        struct { Expr *e; TypeExpr *typ; } as;
        struct { const char *name; Expr **args; int arg_count; bool is_init; } super;
        struct { Expr *e; } await;
        struct { Stmt **stmts; int count; } block;
    } as;
};

/* ------------------------------------------------------------------ */
/* Statements & declarations.                                          */
/* ------------------------------------------------------------------ */
struct Param { const char *name; TypeExpr *typ; Decl *decl; };

typedef struct CatchClause { const char *var; TypeExpr *typ; Stmt *block; void *decl; int line; } CatchClause;

typedef enum {
    ST_LET, ST_EXPR, ST_BLOCK, ST_IF, ST_WHILE, ST_LOOP, ST_FOR,
    ST_BREAK, ST_CONTINUE, ST_RETURN, ST_THROW, ST_TRY,
    ST_FN, ST_CLASS, ST_STRUCT, ST_IMPORT, ST_EMPTY
} StmtKind;

struct Stmt {
    StmtKind kind;
    int line, col;
    union {
        struct { const char *name; TypeExpr *typ; Expr *init; bool is_const; Decl *decl; } let;
        struct { Expr *e; } expr;
        struct { Stmt **stmts; int count; } block;
        struct { Expr *cond; Stmt *then_b; Stmt *else_b; } if_s;
        struct { Expr *cond; Stmt *body; } while_s;
        struct { Stmt *body; } loop_s;
        struct { const char *var; Expr *iter; Stmt *body; Decl *decl; } for_s;
        struct { Expr *e; } return_s;
        struct { Expr *e; } throw_s;
        struct { Stmt *body; CatchClause *catches; int catch_count; Stmt *finally_b; } try_s;
        struct { FnDecl *fn; } fn_s;
        struct { ClassDecl *cls; } class_s;
        struct { StructDecl *st; } struct_s;
        struct { const char *module; const char **names; int name_count; bool from_style; } import;
    } as;
};

struct FnDecl {
    const char *name;
    Param *params;
    int param_count;
    TypeExpr *ret;
    Stmt *body;
    bool is_async, is_private;
    const char **generics;
    int generic_count;
    Decl *decl;             /* self declaration inside module scope */
    int line;
    /* filled by codegen */
    int bc_index;
};

typedef struct FieldDecl {
    bool is_const;
    const char *name;
    TypeExpr *typ;
    Expr *default_expr;
    Decl *decl;
    int line;
} FieldDecl;

typedef struct ClassDecl {
    const char *name;
    const char *super_name;
    struct ClassDecl *resolved_super; /* filled by sema */
    FieldDecl *fields;
    int field_count;
    FnDecl **methods;
    int method_count;
    bool is_private;
    Decl *decl;
    int line;
    /* filled by codegen */
    int bc_index;
} ClassDecl;

typedef struct StructDecl {
    const char *name;
    FieldDecl *fields;
    int field_count;
    bool is_private;
    Decl *decl;
    int line;
    int bc_index;
} StructDecl;

typedef struct {
    Stmt **items;
    int count;
    const char *module_name;
    const char *file;
} Program;

/* ------------------------------------------------------------------ */
/* Constructors (arena-allocated).                                     */
/* ------------------------------------------------------------------ */
Expr  *ast_expr(ExprKind kind, int line, int col, Arena *a);
Stmt  *ast_stmt(StmtKind kind, int line, int col, Arena *a);
TypeExpr *ast_type_named(const char *name, int line, Arena *a);
TypeExpr *ast_type_fn(TypeExpr **params, int nparams, TypeExpr *ret, int line, Arena *a);
Pattern *ast_pattern(int kind, int line, Arena *a);
Param *ast_param(const char *name, TypeExpr *typ, Arena *a);
FieldDecl *ast_field(bool is_const, const char *name, TypeExpr *typ, Expr *def, int line, Arena *a);
FnDecl *ast_fndecl(const char *name, int line, Arena *a);
ClassDecl *ast_classdecl(const char *name, int line, Arena *a);
StructDecl *ast_structdecl(const char *name, int line, Arena *a);
CatchClause *ast_catch(const char *var, TypeExpr *typ, int line, Arena *a);
MatchArm *ast_match_arm(int line, Arena *a);

/* Debug dumper. */
void ast_dump(const Program *p, FILE *out);
void ast_dump_expr(const Expr *e, FILE *out, int indent);
const char *ast_expr_kind_name(ExprKind k);
const char *ast_stmt_kind_name(StmtKind k);

#endif
