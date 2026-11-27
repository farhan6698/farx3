/*
 * Farx - Intermediate Representation.
 *
 * The semantic-checked AST is lowered to a linear, register-based IR
 * with symbolic labels. A light optimizer (constant folding, jump
 * threading, dead store elimination) runs before codegen lowers the IR
 * to register bytecode.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_IR_H
#define FARX_IR_H

#include "farx.h"
#include "ast/ast.h"

typedef enum {
    IR_LABEL,
    IR_LOAD_CONST,     /* dst, (iconst/fconst/sconst via u)             */
    IR_LOAD_GLOBAL,    /* dst, name                                     */
    IR_SET_GLOBAL,     /* name, src(dst)                                */
    IR_MOVE,           /* dst, src(a)                                   */
    IR_BINOP,          /* dst, a, b, op(aux: TokenKind)                 */
    IR_UNOP,           /* dst, a, op(aux: TokenKind)                    */
    IR_LEN,            /* dst, a                                        */
    IR_JUMP,           /* label                                         */
    IR_JIF,            /* a (falsey jumps), label                       */
    IR_CALL,           /* dst, fnreg(a), args                           */
    IR_CALL_METHOD,    /* dst, obj(a), name, args                       */
    IR_CALL_SUPER,     /* dst, name, args (receiver = self slot 0)      */
    IR_SUPER_INIT,     /* name = "init", args                           */
    IR_RETURN,         /* src(a)                                        */
    IR_CLOSURE,        /* dst, fn, captures                             */
    IR_LOAD_UPVAL,     /* dst, aux=upvalue index                        */
    IR_STORE_UPVAL,    /* a=src, aux=upvalue index                      */
    IR_CLOSE_UPVAL,    /* a (slot)                                      */
    IR_NEW_ARRAY,      /* dst, elems                                    */
    IR_NEW_MAP,        /* dst, key names[], val regs                    */
    IR_INDEX_GET,      /* dst, obj, idx                                 */
    IR_INDEX_SET,      /* obj, idx, src(dst)                            */
    IR_PROP_GET,       /* dst, obj, name                                */
    IR_PROP_SET,       /* obj, name, src(dst)                           */
    IR_NEW_INSTANCE,   /* dst, cls (ClassDecl*), args, flag=is_struct   */
    IR_CLASS_DEF,      /* dst, cls (ClassDecl*)                         */
    IR_RANGE,          /* dst, lo(a), hi(b), flag=inclusive             */
    IR_THROW,          /* src(a)                                        */
    IR_TRY_ENTER,      /* label(catch/finally addr), aux=kind, b=errreg */
    IR_TRY_EXIT,
    IR_FINALLY_RESUME,
    IR_BREAK_OP,       /* label (loop end)                              */
    IR_CONTINUE_OP,    /* label (loop incr/cond)                        */
    IR_FOR_INIT,       /* dst_iter, src(a)                              */
    IR_FOR_NEXT,       /* iter(a), dst(val), label=body, aux=end label  */
    IR_STR,            /* dst, a  (to-string for interpolation)         */
    IR_IS,             /* dst, a, name (type name)                      */
    IR_CAST,           /* dst, a, name (type name)                      */
    IR_ARR_REST,       /* dst, src(a), aux=start index                  */
    IR_ASYNC_CALL,     /* dst, fnreg(a), args                           */
    IR_AWAIT,          /* dst, a                                        */
    IR_IMPORT,         /* dst, name                                     */
    IR_NOP
} IrKind;

#define IR_TRY_CATCH   1
#define IR_TRY_FINALLY 2

typedef struct IrUpval {
    bool from_parent_slot; /* true: parent local slot; false: parent upvalue */
    int index;
    Decl *decl;
} IrUpval;


typedef struct IrFunc IrFunc;

typedef struct IrOp {
    IrKind kind;
    int dst, a, b;
    int aux;            /* TokenKind / try kind / start index / end label */
    int label;
    const char *name;
    IrUpval *upvals;
    int upval_count;
    int *args;          /* operand register numbers */
    int arg_count;
    ClassDecl *cls;
    StructDecl *st;
    IrFunc *fn;         /* IR_CLOSURE target function */
    bool flag;          /* inclusive range / is_struct */
    /* literal payloads */
    i64 iconst;
    f64 fconst;
    const char *sconst;
    int line;
} IrOp;

typedef struct IrFunc {
    const char *name;
    bool is_async;
    bool is_method;
    int nparams;        /* includes self for methods */
    int nregs;
    IrOp *ops;
    int op_count, op_cap;
    int label_count;
    int id;             /* index inside IrModule (set after build) */
    FnDecl *src;
    void *bc_out;       /* BcFn* assigned during codegen */
} IrFunc;

typedef struct IrModule {
    IrFunc **funcs;
    int count, cap;
    Program *prog;
} IrModule;

/* Build IR from a sema-checked program. */
IrModule *ir_build(Program *prog, Arena *a, Errors *errs);

/* Optimizations: constant folding + jump threading + dead stores. */
void ir_optimize(IrModule *m, Arena *a);

/* Debug dump. */
void ir_dump(const IrModule *m, FILE *out);

/* Upvalue table of a function (built during ir_build). */
int ir_upvals_of(IrFunc *f, IrUpval **out);

#endif
