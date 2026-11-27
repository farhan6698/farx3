/*
 * Farx - Bytecode module representation and serialization.
 *
 * Codegen lowers IR into a BcModule: a constant pool, a list of
 * register-bytecode functions with line tables, and class metadata.
 * `farx build` serializes it to .fxm files; the VM (or `farx exec`)
 * deserializes and runs them.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_BYTECODE_H
#define FARX_BYTECODE_H

#include "farx.h"

/* ------------------------------------------------------------------ */
/* Opcodes.                                                            */
/* ------------------------------------------------------------------ */
typedef enum {
    BC_NOP = 0,
    BC_LOAD_CONST,   /* dst u16, kidx u16                                  */
    BC_LOAD_NIL,     /* dst u16                                            */
    BC_MOVE,         /* dst u16, src u16                                   */
    BC_LOAD_GLOBAL,  /* dst u16, nameidx u16                               */
    BC_SET_GLOBAL,   /* nameidx u16, src u16                               */
    BC_ADD, BC_SUB, BC_MUL, BC_DIV, BC_MOD, BC_POW,          /* dst a b   */
    BC_EQ, BC_NEQ, BC_LT, BC_GT, BC_LTE, BC_GTE,             /* dst a b   */
    BC_BAND, BC_BOR, BC_BXOR, BC_SHL, BC_SHR,                /* dst a b   */
    BC_NEG, BC_NOT, BC_BITNOT,                               /* dst a     */
    BC_STR,          /* dst u16, a u16                                     */
    BC_IS,           /* dst u16, a u16, typename u16                       */
    BC_CAST,         /* dst u16, a u16, typename u16                       */
    BC_JUMP,         /* off i32 (relative to instruction start)            */
    BC_JIF,          /* a u16, off i32                                     */
    BC_CALL,         /* dst u16, fn u16, argc u16, argv u16 * argc         */
    BC_CALL_METHOD,  /* dst u16, obj u16, name u16, argc u16, argv...      */
    BC_CALL_SUPER,   /* dst u16, name u16, argc u16, argv...               */
    BC_SUPER_INIT,   /* name u16, argc u16, argv...                        */
    BC_RETURN,       /* src u16                                            */
    BC_CLOSURE,      /* dst u16, fnidx u16, nup u8, {u8,u16}*              */
    BC_LOAD_UPVAL,   /* dst u16, idx u16                                   */
    BC_STORE_UPVAL,  /* idx u16, src u16                                   */
    BC_CLOSE_UPVAL,  /* slot u16                                           */
    BC_NEW_ARRAY,    /* dst u16, argc u16, elems...                        */
    BC_NEW_MAP,      /* dst u16, argc u16, {key u16, val u16}*             */
    BC_INDEX_GET,    /* dst u16, obj u16, idx u16                          */
    BC_INDEX_SET,    /* obj u16, idx u16, src u16                          */
    BC_PROP_GET,     /* dst u16, obj u16, name u16                         */
    BC_PROP_SET,     /* obj u16, name u16, src u16                         */
    BC_NEW_INSTANCE, /* dst u16, clsidx u16, argc u16, argv...             */
    BC_NEW_STRUCT,   /* dst u16, clsidx u16, argc u16, argv...             */
    BC_CLASS_DEF,    /* dst u16, clsidx u16                                */
    BC_RANGE,        /* dst u16, lo u16, hi u16, incl u8                   */
    BC_THROW,        /* src u16                                            */
    BC_RETHROW,
    BC_TRY_ENTER,    /* off i32 (handler), kind u8, errslot u16            */
    BC_TRY_EXIT,
    BC_FINALLY_RESUME,
    BC_BREAK,        /* off i32                                            */
    BC_CONTINUE,     /* off i32                                            */
    BC_FOR_INIT,     /* iter u16, src u16                                  */
    BC_FOR_NEXT,     /* iter u16, dst u16, body off i32, end off i32       */
    BC_ARR_REST,     /* dst u16, src u16, start u16                        */
    BC_IMPORT,       /* dst u16, name u16                                  */
    BC_AWAIT,        /* dst u16, a u16                                     */
} BcOp;

/* try kinds */
#define BC_TRY_CATCH   1
#define BC_TRY_FINALLY 2

/* ------------------------------------------------------------------ */
/* Module structures.                                                  */
/* ------------------------------------------------------------------ */
typedef struct {
    int kind; /* 0 = string, 1 = int, 2 = float */
    i64 i;
    f64 f;
    const char *s;
} BcConst;

typedef struct {
    const char *name;
    const char *file;
    int arity;
    int nslots;
    int nupvals;
    bool is_async;
    bool is_method;
    u8 *code;
    int code_len;
    u32 *line_offsets; /* per instruction */
    u32 *line_values;
    int line_count;
} BcFn;

typedef struct {
    const char *name;
    const char *super_name;
    bool is_struct;
    const char **field_names;
    int *field_default_fn; /* function index or -1 */
    int field_count;
    const char **method_names;
    int *method_fns;
    int method_count;
    int self_index; /* index inside module */
} BcClass;

typedef struct {
    const char *module_name;
    const char *file;
    BcConst *consts;
    int const_count;
    BcFn **fns;
    int fn_count;
    BcClass **classes;
    int class_count;
} BcModule;

BcModule *bc_module_new(void);
int bc_const_intern(BcModule *m, BcConst c);
u32 bc_line_for(const BcFn *fn, u32 offset);

/* Serialization (.fxm). Returns malloc'd buffer; caller frees. */
u8 *bc_serialize(const BcModule *m, size_t *out_len);
/* Deserialization. Returns NULL on invalid input. */
BcModule *bc_deserialize(const u8 *data, size_t len);
void bc_module_free(BcModule *m);

/* Disassembler for `farx --dump-bc`. */
void bc_disassemble(const BcModule *m, FILE *out);

#endif
