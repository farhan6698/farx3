/*
 * Farx - Runtime: values, heap objects and the garbage collector.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_VM_H
#define FARX_VM_H

#include "farx.h"
#include "compiler/bytecode.h"
#include "lexer/lexer.h"

typedef struct VM VM;
typedef struct Obj Obj;
typedef struct Task Task;
typedef struct ObjModule ObjModule;
typedef struct ObjFuture ObjFuture;
typedef struct ObjClass ObjClass;

/* ------------------------------------------------------------------ */
/* Values.                                                             */
/* ------------------------------------------------------------------ */
typedef enum { VAL_NIL, VAL_BOOL, VAL_INT, VAL_FLOAT, VAL_OBJ } ValKind;

typedef struct Value {
    ValKind kind;
    union { bool b; i64 i; f64 f; Obj *o; } as;
} Value;

typedef enum {
    OBJ_STRING, OBJ_ARRAY, OBJ_MAP, OBJ_RANGE, OBJ_ITER, OBJ_UPVAL,
    OBJ_FN, OBJ_NATIVE, OBJ_BOUND, OBJ_CLASS, OBJ_INSTANCE, OBJ_MODULE,
    OBJ_FUTURE
} ObjKind;

struct Obj {
    ObjKind kind;
    bool marked;
    Obj *next;
};

typedef struct { Obj obj; int len; u32 hash; char *chars; } ObjString;
typedef struct { Obj obj; Value *items; int len, cap; } ObjArray;
typedef struct { u32 hash; Value key, val; u8 state; } MapEnt; /* 0 empty 1 used 2 tomb */
typedef struct { Obj obj; MapEnt *ents; int cap, len, tombs; int *order; int order_len, order_cap; } ObjMap;
typedef struct { Obj obj; i64 lo, hi; bool inc; } ObjRange;
typedef struct { Obj obj; Value coll; i64 pos; } ObjIter;
typedef struct ObjUpval { Obj obj; Value *loc; Value closed; struct ObjUpval *open_next; } ObjUpval;
struct ObjNative;
typedef Value (*NativeFn)(VM *vm, struct ObjNative *self, Value *args, int argc);
typedef struct ObjNative { Obj obj; const char *name; NativeFn fn; int arity; bool variadic; void *ctx; } ObjNative;
typedef struct { Obj obj; Value recv; Obj *method; } ObjBound;
typedef struct ObjFn { Obj obj; BcFn *fn; ObjUpval **up; ObjModule *mod; } ObjFn;
typedef struct ObjClass {
    Obj obj;
    const char *name;
    ObjClass *super;
    bool is_struct;
    const char **field_names;
    BcFn **field_defaults; /* NULL when none */
    int field_count;
    const char **method_names;
    ObjFn **methods;
    int method_count;
} ObjClass;
typedef struct { Obj obj; ObjClass *cls; Value *fields; } ObjInstance;
typedef struct Env { struct EnvEnt { char *key; Value val; bool used; } *ents; int cap, len; } Env;
struct ObjModule { Obj obj; const char *name; Env globals; void *bc; /* BcModule* */ };
struct ObjFuture { Obj obj; bool done, failed; Value result; Task **waiters; int waiter_count, waiter_cap; };

/* ------------------------------------------------------------------ */
/* Constructors / helpers (value.c).                                   */
/* ------------------------------------------------------------------ */
Value val_nil(void);
Value val_bool(bool b);
Value val_int(i64 i);
Value val_float(f64 f);
Value val_obj(Obj *o);

ObjString *vm_new_string(VM *vm, const char *chars, int len);
ObjString *vm_new_string_from(VM *vm, const char *s);
ObjArray *vm_new_array(VM *vm, int cap);
ObjMap *vm_new_map(VM *vm);
ObjRange *vm_new_range(VM *vm, i64 lo, i64 hi, bool inc);
ObjIter *vm_new_iter(VM *vm, Value coll);
ObjFn *vm_new_fn(VM *vm, BcFn *fn, ObjModule *mod);
ObjNative *vm_new_native(VM *vm, const char *name, NativeFn fn, int arity, bool variadic);
ObjClass *vm_new_class(VM *vm, const char *name, bool is_struct);
ObjInstance *vm_new_instance(VM *vm, ObjClass *cls);
ObjModule *vm_new_module(VM *vm, const char *name);
ObjFuture *vm_new_future(VM *vm);
ObjUpval *vm_new_upval(VM *vm, Value *loc);

bool val_truthy(Value v);
bool val_eq(Value a, Value b);
u32 val_hash(Value v);
char *val_to_string(VM *vm, Value v);        /* malloc'd */
void vm_print_value(VM *vm, FILE *out, Value v);

/* array / map ops */
void vm_array_push(VM *vm, ObjArray *arr, Value v);
bool vm_map_set(VM *vm, ObjMap *m, Value key, Value val); /* false if unhashable key */
bool vm_map_get(ObjMap *m, Value key, Value *out);
bool vm_map_remove(ObjMap *m, Value key);

/* env */
void env_init(Env *e);
void env_free(Env *e);
bool env_get(Env *e, const char *key, Value *out);
void env_set(Env *e, const char *key, Value v); /* copies key */

/* GC */
void vm_gc_collect(VM *vm);
void vm_push_root(VM *vm, Value *v);
void vm_pop_root(VM *vm);
void vm_free_objects(VM *vm);

/* struct copy semantics */
void vm_write_value(VM *vm, Value *dst, Value src);

/* ------------------------------------------------------------------ */
/* VM core (vm.c).                                                     */
/* ------------------------------------------------------------------ */
typedef enum { T_READY, T_RUNNING, T_WAITING, T_DONE, T_FAILED } TaskState;

typedef struct TryEntry { u8 *handler_ip; u8 kind; int err_slot; } TryEntry;

typedef struct Frame {
    BcFn *fn;
    u8 *ip;
    Value *slots;
    ObjUpval **upvals;
    ObjModule *mod_env;     /* globals of the owning module */
    BcModule *mod_bc;       /* constants of the owning module */
    TryEntry *tries;
    int try_top, try_cap;
    struct Frame *caller;
    Value *ret_slot;        /* where RETURN stores the result */
    int pending_kind;       /* 0 none / 1 return / 2 break / 3 continue / 4 throw */
    Value pending_val;
    u8 *pending_ip;
    /* constructor protocol: init() frames write `self` into ctor_dst */
    Value *ctor_dst;
    int depth;              /* call-chain depth (1 = outermost frame) */
} Frame;

struct Task {
    Frame *frame;
    TaskState state;
    ObjFuture *waiting_on;
    double wake_at;
    Value result;
    bool has_result;
    Value error;
    bool has_error;
    struct Task *qnext;
    struct Task *allnext;
    ObjUpval *open_upvals;
    int id;
};

typedef struct Timer { double at; ObjFuture *fut; } Timer;

struct VM {
    Obj *objects;
    size_t bytes_allocated, gc_threshold;
    size_t gc_cycles;

    Value **roots;
    int root_count, root_cap;

    Task *cur_task;
    Task *ready_head, *ready_tail;
    Task *all_tasks;
    int next_task_id;

    Timer *timers;
    int timer_count, timer_cap;

    ObjModule *main_module;
    ObjModule **modules;
    int module_count, module_cap;

    /* output hooks */
    void (*write_fn)(VM *vm, const char *data, size_t len);
    void *write_ctx;

    /* error state */
    Value thrown;
    StrBuf traceback;
    bool has_uncaught;

    int exit_code;
    bool main_done;
    bool force_exit;
    char **sys_args;
    int sys_argc;
    /* net polling hook (net.c) */
    int (*poll_hook)(VM *vm, int timeout_ms);
    void *net_ctx;
    int pending_io; /* io operations in flight (deadlock detection) */
    double (*now_ms)(void); /* wall clock, milliseconds */

    /* module loading hook (pipeline.c): import a module by name */
    ObjModule *(*import_hook)(VM *vm, const char *name, const char *from_file);

    /* native-instance method / property hooks (net.c) */
    bool (*method_hook)(VM *vm, Value obj, const char *name, Value *args, int argc, Value *out, bool *is_async);
    bool (*prop_hook)(VM *vm, Value obj, const char *name, Value *out);
    bool (*prop_set_hook)(VM *vm, Value obj, const char *name, Value v);

    /* pending native exception */
    Value native_thrown;
    bool native_throw_flag;
    Value scratch; /* ret slot for super.init frames */
    double time_base;

    Task *main_task;
    bool main_scheduled;
    Value current_exc; /* exception being handled (for rethrow) */

    /* ---- safety guards (Farx 2.0: no more runaway crashes) ---- */
    u64 step_count;        /* instructions executed in this run */
    u64 step_budget;       /* 0 = unlimited */
    int max_call_depth;    /* recursion limit (0 = default 200) */
    size_t max_heap_bytes; /* heap cap for user data (0 = default 256 MB) */
    volatile int cancel_flag; /* set by vm_cancel(): stop at next check */
    const char *stdin_data;   /* buffered stdin (Android console input) */
    size_t stdin_len, stdin_pos;

    /* ---- UI core + 2D graphics host bridge (ui.* / gfx.* modules) ----
       Installed by the platform host (Android JNI). NULL = headless:
       ui/gfx calls are safely ignored, events return nil. */
    Value (*ui_host)(VM *vm, void *ctx, const char *op, Value *args, int argc);
    void *ui_ctx;

    /* ---- blocking input hook (Android: console input box) ----
       Returns a malloc'd line (no newline) or NULL = EOF. When set it
       replaces the buffered stdin_data / real stdin in nat_input. */
    char *(*input_hook)(VM *vm, void *ctx);
    void *input_ctx;
};

VM *vm_create(void);
void vm_destroy(VM *vm);
void vm_register_module(VM *vm, ObjModule *mod);
ObjModule *vm_find_module(VM *vm, const char *name);

/* Run a compiled module: executes init, then main() if present.
   Returns process exit code. */
int vm_run_module(VM *vm, BcModule *m, int argc, char **argv);
/* Run one task until it suspends/finishes (scheduler internal). */
typedef enum { EXEC_DONE, EXEC_SUSPENDED, EXEC_FAILED } ExecStatus;
ExecStatus vm_exec(Task *t);
/* Resume machinery used by the scheduler */
void vm_schedule_ready(Task *t);
void vm_resolve_future(VM *vm, ObjFuture *f, Value result);
void vm_fail_future(VM *vm, ObjFuture *f, Value error);

/* throwing */
void vm_throw(VM *vm, Value v); /* longjmp-free: sets unwind state */
void vm_runtime_error(VM *vm, int line, const char *fmt, ...);

/* entry helpers used by natives */
Value vm_spawn_fn(VM *vm, Value fnval, Value *args, int argc);

/* output */
void vm_write(VM *vm, const char *data, size_t len);

/* ---- safety guard API (Farx 2.0) ----
   vm_set_limits caps recursion depth, heap growth and total executed
   instructions so a runaway program raises a clean Farx error instead
   of eating all memory. vm_cancel() asks the VM to stop at the next
   guard check (used by the SE FARX stop button). */
void vm_set_limits(VM *vm, int max_call_depth, size_t max_heap_bytes, u64 step_budget);
void vm_cancel(VM *vm);
bool vm_is_cancelled(const VM *vm);
/* Feed stdin to the VM as a buffer (used on Android; NULL = real stdin). */
void vm_set_stdin(VM *vm, const char *data);

#endif
