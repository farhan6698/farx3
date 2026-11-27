/*
 * Farx - Virtual machine: register bytecode interpreter, call frames,
 * closures/upvalues, exceptions with try/catch/finally, classes and
 * the async event-loop scheduler.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#define _POSIX_C_SOURCE 200809L
#include "vm.h"
#include <math.h>
#include <stdarg.h>
#include <time.h>

/* single-VM-per-process model */
static VM *g_active_vm = NULL;

/* ------------------------------------------------------------------ */
/* Decode helpers.                                                     */
/* ------------------------------------------------------------------ */
#define NEXT_U16(v) ((v) = (u16)(ip[0] | (ip[1] << 8)), ip += 2)
#define NEXT_I32(v) ((v) = (i32)((u32)ip[0] | ((u32)ip[1] << 8) | ((u32)ip[2] << 16) | ((u32)ip[3] << 24)), ip += 4)

double vm_wall_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
double vm_mono_ms(void);
static double mono_ms(void) { return vm_mono_ms(); }
double vm_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

/* ------------------------------------------------------------------ */
/* VM lifecycle.                                                       */
/* ------------------------------------------------------------------ */
VM *vm_create(void) {
    VM *vm = xmalloc(sizeof(VM));
    memset(vm, 0, sizeof(VM));
    vm->gc_threshold = 4u << 20;
    vm->scratch = val_nil();
    vm->current_exc = val_nil();
    vm->time_base = mono_ms();
    return vm;
}

static void free_frame_chain(Frame *f) {
    while (f) {
        Frame *c = f->caller;
        free(f->slots);
        free(f->tries);
        free(f);
        f = c;
    }
}

void vm_destroy(VM *vm) {
    vm_free_objects(vm);
    for (Task *t = vm->all_tasks; t;) {
        Task *n = t->allnext;
        if (t->frame) free_frame_chain(t->frame);
        free(t);
        t = n;
    }
    free(vm->timers);
    free(vm->modules);
    free(vm->roots);
    sb_free(&vm->traceback);
    free(vm);
}

void vm_register_module(VM *vm, ObjModule *mod) {
    if (vm->module_count >= vm->module_cap) {
        vm->module_cap = vm->module_cap ? vm->module_cap * 2 : 8;
        vm->modules = xrealloc(vm->modules, sizeof(ObjModule *) * (size_t)vm->module_cap);
    }
    vm->modules[vm->module_count++] = mod;
}

ObjModule *vm_find_module(VM *vm, const char *name) {
    for (int i = 0; i < vm->module_count; i++)
        if (strcmp(vm->modules[i]->name, name) == 0) return vm->modules[i];
    return NULL;
}

void vm_write(VM *vm, const char *data, size_t len) {
    if (vm->write_fn) vm->write_fn(vm, data, len);
    else fwrite(data, 1, len, stdout);
}

void vm_runtime_error(VM *vm, int line, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    StrBuf sb; sb_init(&sb);
    sb_vprintf(&sb, fmt, ap);
    va_end(ap);
    if (line > 0) sb_printf(&sb, " (at line %d)", line);
    vm->native_thrown = val_obj((Obj *)vm_new_string_from(vm, sb.data ? sb.data : ""));
    vm->native_throw_flag = true;
    sb_free(&sb);
}

/* ------------------------------------------------------------------ */
/* Frames.                                                             */
/* ------------------------------------------------------------------ */
static Frame *frame_new(VM *vm, BcFn *fn, ObjModule *mod, Frame *caller) {
    Frame *f = xmalloc(sizeof(Frame));
    memset(f, 0, sizeof(Frame));
    f->fn = fn;
    f->ip = fn->code;
    f->caller = caller;
    f->mod_env = mod;
    f->mod_bc = fn ? NULL : NULL; /* set by caller from the module */
    int nslots = fn->nslots > 0 ? fn->nslots : 1;
    f->slots = xmalloc(sizeof(Value) * (size_t)nslots);
    vm->bytes_allocated += sizeof(Value) * (size_t)nslots;
    for (int i = 0; i < nslots; i++) f->slots[i] = val_nil();
    /* upvals are set by the caller to the closure's shared array */
    return f;
}

/* frame for a closure: mod info comes from the ObjFn */
static Frame *frame_for_fn(VM *vm, ObjFn *fn, Frame *caller) {
    Frame *f = frame_new(vm, fn->fn, fn->mod, caller);
    f->mod_bc = fn->mod ? (BcModule *)fn->mod->bc : NULL;
    return f;
}

static void close_frame_upvals(Task *t, Frame *f) {
    ObjUpval **p = &t->open_upvals;
    int nslots = f->fn->nslots > 0 ? f->fn->nslots : 1;
    while (*p) {
        ObjUpval *u = *p;
        if (u->loc >= f->slots && u->loc < f->slots + nslots) {
            u->closed = *u->loc;
            u->loc = &u->closed;
            *p = u->open_next;
        } else {
            p = &u->open_next;
        }
    }
}

static void free_frame(VM *vm, Task *t, Frame *f) {
    close_frame_upvals(t, f);
    int nslots = f->fn->nslots > 0 ? f->fn->nslots : 1;
    vm->bytes_allocated -= sizeof(Value) * (size_t)nslots;
    free(f->slots);
    free(f->tries);
    free(f);
}

static ObjUpval *capture_upval(VM *vm, Task *t, Value *loc) {
    for (ObjUpval *u = t->open_upvals; u; u = u->open_next)
        if (u->loc == loc) return u;
    ObjUpval *u = vm_new_upval(vm, loc);
    u->open_next = t->open_upvals;
    t->open_upvals = u;
    return u;
}

/* ------------------------------------------------------------------ */
/* Scheduler queues.                                                   */
/* ------------------------------------------------------------------ */
static void task_push(VM *vm, Task *t) {
    t->qnext = NULL;
    if (vm->ready_tail) vm->ready_tail->qnext = t;
    else vm->ready_head = t;
    vm->ready_tail = t;
}
static Task *task_pop(VM *vm) {
    Task *t = vm->ready_head;
    if (t) {
        vm->ready_head = t->qnext;
        if (!vm->ready_head) vm->ready_tail = NULL;
        t->qnext = NULL;
    }
    return t;
}
static void all_tasks_add(VM *vm, Task *t) {
    t->allnext = vm->all_tasks;
    vm->all_tasks = t;
}
static void all_tasks_remove(VM *vm, Task *t) {
    Task **p = &vm->all_tasks;
    while (*p) {
        if (*p == t) { *p = t->allnext; return; }
        p = &(*p)->allnext;
    }
}

void vm_resolve_future(VM *vm, ObjFuture *f, Value result) {
    if (f->done) return;
    f->done = true;
    f->failed = false;
    vm_write_value(vm, &f->result, result);
    for (int i = 0; i < f->waiter_count; i++) {
        Task *t = f->waiters[i];
        if (t->state == T_WAITING) {
            t->state = T_READY;
            task_push(vm, t);
        }
    }
    f->waiter_count = 0;
}

void vm_fail_future(VM *vm, ObjFuture *f, Value error) {
    if (f->done) return;
    f->done = true;
    f->failed = true;
    vm_write_value(vm, &f->result, error);
    for (int i = 0; i < f->waiter_count; i++) {
        Task *t = f->waiters[i];
        if (t->state == T_WAITING) {
            t->state = T_READY;
            task_push(vm, t);
        }
    }
    f->waiter_count = 0;
}

void vm_add_timer(VM *vm, double at, ObjFuture *f) {
    if (vm->timer_count >= vm->timer_cap) {
        vm->timer_cap = vm->timer_cap ? vm->timer_cap * 2 : 8;
        vm->timers = xrealloc(vm->timers, sizeof(Timer) * (size_t)vm->timer_cap);
    }
    vm->timers[vm->timer_count].at = at;
    vm->timers[vm->timer_count].fut = f;
    vm->timer_count++;
}

/* ------------------------------------------------------------------ */
/* spawn bookkeeping: task -> future mapping.                          */
/* ------------------------------------------------------------------ */
typedef struct SpawnRec { Task *t; ObjFuture *f; } SpawnRec;
static SpawnRec *g_spawns = NULL;
static int g_spawns_len = 0, g_spawns_cap = 0;

void vm_spawn_register(VM *vm, Task *t, ObjFuture *f) {
    (void)vm;
    if (g_spawns_len >= g_spawns_cap) {
        g_spawns_cap = g_spawns_cap ? g_spawns_cap * 2 : 8;
        g_spawns = xrealloc(g_spawns, sizeof(SpawnRec) * (size_t)g_spawns_cap);
    }
    g_spawns[g_spawns_len].t = t;
    g_spawns[g_spawns_len].f = f;
    g_spawns_len++;
}
static ObjFuture *spawn_future_of(Task *t) {
    for (int i = 0; i < g_spawns_len; i++)
        if (g_spawns[i].t == t) return g_spawns[i].f;
    return NULL;
}
static void spawn_forget(Task *t) {
    for (int i = 0; i < g_spawns_len; i++)
        if (g_spawns[i].t == t) {
            g_spawns[i] = g_spawns[g_spawns_len - 1];
            g_spawns_len--;
            return;
        }
}

/* async fn / spawn: create task + future */
static Value create_task_for_fn(VM *vm, ObjFn *fn, Value self, Value *args, int argc) {
    ObjFuture *fut = vm_new_future(vm);
    Task *t = xmalloc(sizeof(Task));
    memset(t, 0, sizeof(Task));
    t->id = vm->next_task_id++;
    t->state = T_READY;
    Frame *f = frame_for_fn(vm, fn, NULL);
    f->slots[0] = self;
    for (int i = 0; i < argc && i + 1 < fn->fn->nslots; i++)
        vm_write_value(vm, &f->slots[1 + i], args[i]);
    t->frame = f;
    all_tasks_add(vm, t);
    vm_spawn_register(vm, t, fut);
    task_push(vm, t);
    return val_obj((Obj *)fut);
}

Value vm_spawn_fn(VM *vm, Value fnval, Value *args, int argc) {
    if (fnval.kind == VAL_OBJ && fnval.as.o->kind == OBJ_FN) {
        ObjFn *fn = (ObjFn *)fnval.as.o;
        if (fn->fn->is_async) {
            /* calling an async fn already creates a task; just call it */
            return create_task_for_fn(vm, fn, val_nil(), args, argc);
        }
        return create_task_for_fn(vm, fn, val_nil(), args, argc);
    }
    if (fnval.kind == VAL_OBJ && fnval.as.o->kind == OBJ_FUTURE)
        return fnval;
    return val_nil();
}

/* ------------------------------------------------------------------ */
/* Exception unwinding.                                                */
/* ------------------------------------------------------------------ */
static void traceback_line(VM *vm, Frame *f) {
    u32 line = bc_line_for(f->fn, (u32)(f->ip - f->fn->code));
    sb_printf(&vm->traceback, "  at %s (%s:%u)\n", f->fn->name,
              f->fn->file ? f->fn->file : "?", line);
}

static bool unwind(VM *vm, Task *t, Value exc) {
    vm->current_exc = exc;
    Frame *f = t->frame;
    while (f) {
        while (f->try_top > 0) {
            TryEntry te = f->tries[--f->try_top];
            if (te.kind == BC_TRY_CATCH) {
                f->slots[te.err_slot] = exc;
                f->ip = te.handler_ip;
                t->frame = f;
                return true;
            }
            f->pending_kind = 4;
            f->pending_val = exc;
            f->ip = te.handler_ip;
            t->frame = f;
            return true;
        }
        traceback_line(vm, f);
        Frame *caller = f->caller;
        free_frame(vm, t, f);
        f = caller;
    }
    t->frame = NULL;
    return false;
}

static void vm_do_throw(VM *vm, Task *t, Value exc) {
    if (exc.kind == VAL_INT || exc.kind == VAL_FLOAT || exc.kind == VAL_NIL ||
        exc.kind == VAL_BOOL) {
        char *s = val_to_string(vm, exc);
        exc = val_obj((Obj *)vm_new_string_from(vm, s));
        free(s);
    }
    if (!unwind(vm, t, exc)) {
        vm->has_uncaught = true;
        vm->thrown = exc;
        t->state = T_FAILED;
        t->has_error = true;
        t->error = exc;
    }
}

/* ------------------------------------------------------------------ */
/* Builtin method dispatch (implemented in natives.c).                 */
/* ------------------------------------------------------------------ */
extern Value vm_run_sync(VM *vm, Value fnval, Value *args, int argc);
extern bool natives_call_method(VM *vm, Value obj, const char *name,
                                Value *args, int argc, Value *out);
extern bool natives_is_builtin_method(Value obj, const char *name);

static ObjFn *class_find_method(ObjClass *c, const char *name) {
    for (ObjClass *k = c; k; k = k->super)
        for (int i = 0; i < k->method_count; i++)
            if (strcmp(k->method_names[i], name) == 0) return k->methods[i];
    return NULL;
}

/* field_names are flattened across the inheritance chain at class
   definition time, so a lookup is a simple scan */
static int class_field_index(ObjClass *c, const char *name) {
    for (int i = 0; i < c->field_count; i++)
        if (strcmp(c->field_names[i], name) == 0) return i;
    return -1;
}

/* ------------------------------------------------------------------ */
/* Arithmetic.                                                         */
/* ------------------------------------------------------------------ */
static bool num_of(Value v, f64 *out) {
    if (v.kind == VAL_INT) { *out = (f64)v.as.i; return true; }
    if (v.kind == VAL_FLOAT) { *out = v.as.f; return true; }
    return false;
}

static Value str_concat(VM *vm, ObjString *x, ObjString *y) {
    char *buf = xmalloc((size_t)(x->len + y->len + 1));
    memcpy(buf, x->chars, (size_t)x->len);
    memcpy(buf + x->len, y->chars, (size_t)y->len);
    ObjString *s = vm_new_string(vm, buf, x->len + y->len);
    free(buf);
    return val_obj((Obj *)s);
}

static Value arith(VM *vm, TokenKind op, Value a, Value b, int line);

Value vm_arith_public(VM *vm, TokenKind op, Value a, Value b, int line) {
    return arith(vm, op, a, b, line);
}

static Value arith(VM *vm, TokenKind op, Value a, Value b, int line) {
    if (op == TK_PLUS) {
        if (a.kind == VAL_OBJ && a.as.o->kind == OBJ_STRING &&
            b.kind == VAL_OBJ && b.as.o->kind == OBJ_STRING)
            return str_concat(vm, (ObjString *)a.as.o, (ObjString *)b.as.o);
        if (a.kind == VAL_OBJ && a.as.o->kind == OBJ_ARRAY &&
            b.kind == VAL_OBJ && b.as.o->kind == OBJ_ARRAY) {
            ObjArray *x = (ObjArray *)a.as.o, *y = (ObjArray *)b.as.o;
            ObjArray *r = vm_new_array(vm, x->len + y->len);
            for (int i = 0; i < x->len; i++) vm_array_push(vm, r, x->items[i]);
            for (int i = 0; i < y->len; i++) vm_array_push(vm, r, y->items[i]);
            return val_obj((Obj *)r);
        }
    }
    if (op == TK_EQ || op == TK_NEQ) {
        bool eq = val_eq(a, b);
        return val_bool(op == TK_EQ ? eq : !eq);
    }
    if (op == TK_LT || op == TK_GT || op == TK_LTE || op == TK_GTE) {
        if (a.kind == VAL_OBJ && a.as.o->kind == OBJ_STRING &&
            b.kind == VAL_OBJ && b.as.o->kind == OBJ_STRING) {
            int c = strcmp(((ObjString *)a.as.o)->chars, ((ObjString *)b.as.o)->chars);
            if (op == TK_LT) return val_bool(c < 0);
            if (op == TK_GT) return val_bool(c > 0);
            if (op == TK_LTE) return val_bool(c <= 0);
            return val_bool(c >= 0);
        }
        f64 x, y;
        if (num_of(a, &x) && num_of(b, &y)) {
            if (op == TK_LT) return val_bool(x < y);
            if (op == TK_GT) return val_bool(x > y);
            if (op == TK_LTE) return val_bool(x <= y);
            return val_bool(x >= y);
        }
        vm_runtime_error(vm, line, "comparison requires numbers or strings");
        return val_nil();
    }
    f64 x, y;
    if (!num_of(a, &x) || !num_of(b, &y)) {
        vm_runtime_error(vm, line, "arithmetic requires numeric operands");
        return val_nil();
    }
    bool ints = a.kind == VAL_INT && b.kind == VAL_INT;
    switch (op) {
    case TK_PLUS:
        if (ints) return val_int(a.as.i + b.as.i);
        return val_float(x + y);
    case TK_MINUS:
        if (ints) return val_int(a.as.i - b.as.i);
        return val_float(x - y);
    case TK_STAR:
        if (ints) return val_int(a.as.i * b.as.i);
        return val_float(x * y);
    case TK_SLASH:
        if (ints) {
            if (b.as.i == 0) { vm_runtime_error(vm, line, "division by zero"); return val_nil(); }
            return val_int(a.as.i / b.as.i);
        }
        if (y == 0.0) { vm_runtime_error(vm, line, "division by zero"); return val_nil(); }
        return val_float(x / y);
    case TK_PERCENT:
        if (ints) {
            if (b.as.i == 0) { vm_runtime_error(vm, line, "modulo by zero"); return val_nil(); }
            return val_int(a.as.i % b.as.i);
        }
        return val_float(fmod(x, y));
    case TK_POW:
        if (ints && b.as.i >= 0) {
            i64 r = 1, base = a.as.i, e = b.as.i;
            while (e) {
                if (e & 1) r *= base;
                base *= base;
                e >>= 1;
            }
            return val_int(r);
        }
        return val_float(pow(x, y));
    default:
        return val_nil();
    }
}

Value vm_arith_cmp(VM *vm, TokenKind op, Value a, Value b, int line) {
    return arith(vm, op, a, b, line);
}

static Value str_of(VM *vm, Value v) {
    char *s = val_to_string(vm, v);
    Value r = val_obj((Obj *)vm_new_string_from(vm, s));
    free(s);
    return r;
}

/* ------------------------------------------------------------------ */
/* Return handling (with finally interception + ctor protocol).        */
/* ------------------------------------------------------------------ */
static void do_return(VM *vm, Task *t, Frame **fp, u8 **ipp, Value v) {
    Frame *f = *fp;
    if (f->try_top > 0 && f->tries[f->try_top - 1].kind == BC_TRY_FINALLY) {
        f->pending_kind = 1;
        f->pending_val = v;
        f->ip = f->tries[--f->try_top].handler_ip;
        *ipp = f->ip;
        return;
    }
    if (f->ctor_dst)
        vm_write_value(vm, f->ctor_dst, f->slots[0]);
    else if (f->ret_slot)
        vm_write_value(vm, f->ret_slot, v);
    Frame *caller = f->caller;
    free_frame(vm, t, f);
    t->frame = caller;
    *fp = caller;
    if (caller) {
        *ipp = caller->ip;
    } else {
        t->result = v;
        t->has_result = true;
        t->state = T_DONE;
        *ipp = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Interpreter.                                                        */
/* ------------------------------------------------------------------ */
ExecStatus vm_exec(Task *t) {
    VM *vm = g_active_vm;
    t->state = T_RUNNING;

    Frame *f = t->frame;
    if (!f) return EXEC_DONE;

    for (;;) {
        f = t->frame;
        if (!f) return t->state == T_FAILED ? EXEC_FAILED : EXEC_DONE;
        if (vm->has_uncaught) return EXEC_FAILED;

        u8 *ip = f->ip;
        BcFn *fn = f->fn;
        Value *S = f->slots;
        u8 op = *ip++;
        u8 *op_start = ip - 1;

        switch (op) {
        case BC_NOP:
            break;

        case BC_LOAD_CONST: {
            u16 dst, k;
            NEXT_U16(dst); NEXT_U16(k);
            BcConst *c = &f->mod_bc->consts[k];
            if (c->kind == 0) S[dst] = val_obj((Obj *)vm_new_string_from(vm, c->s));
            else if (c->kind == 1) S[dst] = val_int(c->i);
            else S[dst] = val_float(c->f);
            break;
        }
        case BC_LOAD_NIL: {
            u16 dst;
            NEXT_U16(dst);
            S[dst] = val_nil();
            break;
        }
        case BC_MOVE: {
            u16 dst, src;
            NEXT_U16(dst); NEXT_U16(src);
            vm_write_value(vm, &S[dst], S[src]);
            break;
        }
        case BC_LOAD_GLOBAL: {
            u16 dst, k;
            NEXT_U16(dst); NEXT_U16(k);
            const char *name = f->mod_bc->consts[k].s;
            Value v;
            if (env_get(&f->mod_env->globals, name, &v)) S[dst] = v;
            else {
                vm_runtime_error(vm, (int)bc_line_for(fn, (u32)(ip - fn->code)),
                                 "undefined name '%s'", name);
                Value exc = vm->native_thrown;
                vm->native_throw_flag = false;
                vm_do_throw(vm, t, exc);
                continue;
            }
            break;
        }
        case BC_SET_GLOBAL: {
            u16 k, src;
            NEXT_U16(k); NEXT_U16(src);
            env_set(&f->mod_env->globals, f->mod_bc->consts[k].s, S[src]);
            break;
        }
        case BC_ADD: case BC_SUB: case BC_MUL: case BC_DIV: case BC_MOD: case BC_POW:
        case BC_EQ: case BC_NEQ: case BC_LT: case BC_GT: case BC_LTE: case BC_GTE: {
            u16 dst, a, b;
            NEXT_U16(dst); NEXT_U16(a); NEXT_U16(b);
            TokenKind tk =
                op == BC_ADD ? TK_PLUS : op == BC_SUB ? TK_MINUS :
                op == BC_MUL ? TK_STAR : op == BC_DIV ? TK_SLASH :
                op == BC_MOD ? TK_PERCENT : op == BC_POW ? TK_POW :
                op == BC_EQ ? TK_EQ : op == BC_NEQ ? TK_NEQ :
                op == BC_LT ? TK_LT : op == BC_GT ? TK_GT :
                op == BC_LTE ? TK_LTE : TK_GTE;
            S[dst] = arith(vm, tk, S[a], S[b],
                           (int)bc_line_for(fn, (u32)(ip - fn->code)));
            if (vm->native_throw_flag) {
                Value exc = vm->native_thrown;
                vm->native_throw_flag = false;
                vm_do_throw(vm, t, exc);
                continue;
            }
            break;
        }
        case BC_BAND: case BC_BOR: case BC_BXOR: case BC_SHL: case BC_SHR: {
            u16 dst, a, b;
            NEXT_U16(dst); NEXT_U16(a); NEXT_U16(b);
            if (S[a].kind != VAL_INT || S[b].kind != VAL_INT) {
                vm_runtime_error(vm, (int)bc_line_for(fn, (u32)(ip - fn->code)),
                                 "bitwise operations require Int operands");
                Value exc = vm->native_thrown;
                vm->native_throw_flag = false;
                vm_do_throw(vm, t, exc);
                continue;
            }
            i64 r = 0;
            if (op == BC_BAND) r = S[a].as.i & S[b].as.i;
            else if (op == BC_BOR) r = S[a].as.i | S[b].as.i;
            else if (op == BC_BXOR) r = S[a].as.i ^ S[b].as.i;
            else if (op == BC_SHL) r = S[a].as.i << S[b].as.i;
            else r = S[a].as.i >> S[b].as.i;
            S[dst] = val_int(r);
            break;
        }
        case BC_NEG: case BC_NOT: case BC_BITNOT: {
            u16 dst, a;
            NEXT_U16(dst); NEXT_U16(a);
            if (op == BC_NOT) S[dst] = val_bool(!val_truthy(S[a]));
            else if (op == BC_NEG) {
                if (S[a].kind == VAL_INT) S[dst] = val_int(-S[a].as.i);
                else if (S[a].kind == VAL_FLOAT) S[dst] = val_float(-S[a].as.f);
                else {
                    vm_runtime_error(vm, (int)bc_line_for(fn, (u32)(ip - fn->code)),
                                     "unary '-' requires a number");
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    continue;
                }
            } else {
                if (S[a].kind != VAL_INT) {
                    vm_runtime_error(vm, (int)bc_line_for(fn, (u32)(ip - fn->code)),
                                     "'~' requires Int");
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    continue;
                }
                S[dst] = val_int(~S[a].as.i);
            }
            break;
        }
        case BC_STR: {
            u16 dst, a;
            NEXT_U16(dst); NEXT_U16(a);
            S[dst] = str_of(vm, S[a]);
            break;
        }
        case BC_IS: {
            u16 dst, a, k;
            NEXT_U16(dst); NEXT_U16(a); NEXT_U16(k);
            const char *name = f->mod_bc->consts[k].s;
            Value v = S[a];
            bool res = false;
            if (strcmp(name, "Int") == 0) res = v.kind == VAL_INT;
            else if (strcmp(name, "Float") == 0) res = v.kind == VAL_FLOAT;
            else if (strcmp(name, "String") == 0) res = v.kind == VAL_OBJ && v.as.o->kind == OBJ_STRING;
            else if (strcmp(name, "Bool") == 0) res = v.kind == VAL_BOOL;
            else if (strcmp(name, "Array") == 0) res = v.kind == VAL_OBJ && v.as.o->kind == OBJ_ARRAY;
            else if (strcmp(name, "Map") == 0) res = v.kind == VAL_OBJ && v.as.o->kind == OBJ_MAP;
            else if (strcmp(name, "Any") == 0) res = true;
            else {
                Value cls;
                if (env_get(&f->mod_env->globals, name, &cls) &&
                    cls.kind == VAL_OBJ && cls.as.o->kind == OBJ_CLASS &&
                    v.kind == VAL_OBJ && v.as.o->kind == OBJ_INSTANCE) {
                    ObjClass *target = (ObjClass *)cls.as.o;
                    for (ObjClass *k2 = ((ObjInstance *)v.as.o)->cls; k2; k2 = k2->super)
                        if (k2 == target) { res = true; break; }
                }
            }
            S[dst] = val_bool(res);
            break;
        }
        case BC_CAST: {
            u16 dst, a, k;
            NEXT_U16(dst); NEXT_U16(a); NEXT_U16(k);
            const char *name = f->mod_bc->consts[k].s;
            Value v = S[a];
            int line = (int)bc_line_for(fn, (u32)(ip - fn->code));
            bool ok = true;
            if (strcmp(name, "Int") == 0) {
                if (v.kind == VAL_INT) S[dst] = v;
                else if (v.kind == VAL_FLOAT) S[dst] = val_int((i64)v.as.f);
                else if (v.kind == VAL_BOOL) S[dst] = val_int(v.as.b ? 1 : 0);
                else if (v.kind == VAL_OBJ && v.as.o->kind == OBJ_STRING) {
                    ObjString *s = (ObjString *)v.as.o;
                    char *end;
                    i64 r = strtoll(s->chars, &end, 10);
                    if (end == s->chars || *end != '\0') {
                        vm_runtime_error(vm, line, "cannot parse \"%s\" as Int", s->chars);
                        ok = false;
                    } else S[dst] = val_int(r);
                } else {
                    vm_runtime_error(vm, line, "cannot cast this value to Int");
                    ok = false;
                }
            } else if (strcmp(name, "Float") == 0) {
                f64 x;
                if (num_of(v, &x)) S[dst] = val_float(x);
                else if (v.kind == VAL_OBJ && v.as.o->kind == OBJ_STRING)
                    S[dst] = val_float(strtod(((ObjString *)v.as.o)->chars, NULL));
                else {
                    vm_runtime_error(vm, line, "cannot cast this value to Float");
                    ok = false;
                }
            } else if (strcmp(name, "String") == 0) {
                S[dst] = str_of(vm, v);
            } else if (strcmp(name, "Bool") == 0) {
                S[dst] = val_bool(val_truthy(v));
            } else {
                Value cls;
                if (env_get(&f->mod_env->globals, name, &cls) &&
                    cls.kind == VAL_OBJ && cls.as.o->kind == OBJ_CLASS &&
                    v.kind == VAL_OBJ && v.as.o->kind == OBJ_INSTANCE) {
                    ObjClass *target = (ObjClass *)cls.as.o;
                    bool is = false;
                    for (ObjClass *k2 = ((ObjInstance *)v.as.o)->cls; k2; k2 = k2->super)
                        if (k2 == target) { is = true; break; }
                    if (is) S[dst] = v;
                    else {
                        vm_runtime_error(vm, line, "object is not a '%s'", name);
                        ok = false;
                    }
                } else {
                    vm_runtime_error(vm, line, "invalid cast to '%s'", name);
                    ok = false;
                }
            }
            if (!ok) {
                Value exc = vm->native_thrown;
                vm->native_throw_flag = false;
                vm_do_throw(vm, t, exc);
                continue;
            }
            break;
        }
        case BC_JUMP: {
            i32 off;
            NEXT_I32(off);
            ip = op_start + off;
            break;
        }
        case BC_JIF: {
            u16 a;
            i32 off;
            NEXT_U16(a); NEXT_I32(off);
            if (!val_truthy(S[a])) ip = op_start + off;
            break;
        }
        case BC_CALL: case BC_CALL_METHOD: case BC_CALL_SUPER: case BC_SUPER_INIT: {
            u16 dst = 0, objreg = 0, fnreg = 0, namek = 0, argc = 0;
            u8 *op_start = ip - 1;
            if (op == BC_CALL) { NEXT_U16(dst); NEXT_U16(fnreg); }
            else if (op == BC_CALL_METHOD) { NEXT_U16(dst); NEXT_U16(objreg); NEXT_U16(namek); }
            else if (op == BC_CALL_SUPER) { NEXT_U16(dst); NEXT_U16(namek); }
            else { NEXT_U16(namek); }
            NEXT_U16(argc);

            Value argv[32];
            Value *args = argv;
            Value *heap_args = NULL;
            if (argc > 32) {
                heap_args = xmalloc(sizeof(Value) * (size_t)argc);
                args = heap_args;
            }
            for (int i = 0; i < argc; i++) {
                u16 r;
                NEXT_U16(r);
                args[i] = S[r];
            }
            int line = (int)bc_line_for(fn, (u32)(op_start - fn->code));

            /* f->ip must advance before any frame switch */
            f->ip = ip;

            Value self_v = val_nil();
            Value callee = val_nil();

            if (op == BC_CALL) {
                callee = S[fnreg];
            } else if (op == BC_CALL_METHOD) {
                Value obj = S[objreg];
                const char *name = f->mod_bc->consts[namek].s;
                if (obj.kind == VAL_OBJ) {
                    Obj *o = obj.as.o;
                    if (o->kind == OBJ_INSTANCE) {
                        ObjFn *m = class_find_method(((ObjInstance *)o)->cls, name);
                        if (m) {
                            callee = val_obj((Obj *)m);
                            self_v = obj;
                        } else {
                            /* field holding a function value */
                            int fi = class_field_index(((ObjInstance *)o)->cls, name);
                            if (fi >= 0 && ((ObjInstance *)o)->fields[fi].kind == VAL_OBJ &&
                                (((ObjInstance *)o)->fields[fi].as.o->kind == OBJ_FN ||
                                 ((ObjInstance *)o)->fields[fi].as.o->kind == OBJ_NATIVE)) {
                                callee = ((ObjInstance *)o)->fields[fi];
                            } else if (vm->method_hook &&
                                       vm->method_hook(vm, obj, name, args, argc, &S[dst], NULL)) {
                                if (heap_args) free(heap_args);
                                f = t->frame;
                                if (vm->native_throw_flag) {
                                    Value exc = vm->native_thrown;
                                    vm->native_throw_flag = false;
                                    vm_do_throw(vm, t, exc);
                                    continue;
                                }
                                continue;
                            } else {
                                vm_runtime_error(vm, line, "class '%s' has no method '%s'",
                                                 ((ObjInstance *)o)->cls->name, name);
                                Value exc = vm->native_thrown;
                                vm->native_throw_flag = false;
                                vm_do_throw(vm, t, exc);
                                if (heap_args) free(heap_args);
                                continue;
                            }
                        }
                    } else if (o->kind == OBJ_ARRAY || o->kind == OBJ_STRING ||
                               o->kind == OBJ_MAP || o->kind == OBJ_RANGE) {
                        Value out;
                        if (natives_call_method(vm, obj, name, args, argc, &out)) {
                            vm_write_value(vm, &S[dst], out);
                            if (vm->native_throw_flag) {
                                Value exc = vm->native_thrown;
                                vm->native_throw_flag = false;
                                vm_do_throw(vm, t, exc);
                                if (heap_args) free(heap_args);
                                continue;
                            }
                            if (heap_args) free(heap_args);
                            f->ip = ip;
                            break;
                        }
                        vm_runtime_error(vm, line, "no method '%s' on this value", name);
                        Value exc = vm->native_thrown;
                        vm->native_throw_flag = false;
                        vm_do_throw(vm, t, exc);
                        if (heap_args) free(heap_args);
                        continue;
                    } else if (o->kind == OBJ_MODULE) {
                        Value member;
                        if (env_get(&((ObjModule *)o)->globals, name, &member)) {
                            callee = member;
                            self_v = val_nil();
                        } else {
                            vm_runtime_error(vm, line, "module '%s' has no member '%s'",
                                             ((ObjModule *)o)->name, name);
                            Value exc = vm->native_thrown;
                            vm->native_throw_flag = false;
                            vm_do_throw(vm, t, exc);
                            if (heap_args) free(heap_args);
                            continue;
                        }
                    } else if (o->kind == OBJ_FUTURE && vm->method_hook) {
                        if (vm->method_hook(vm, obj, name, args, argc, &S[dst], NULL)) {
                            if (heap_args) free(heap_args);
                            f->ip = ip;
                            break;
                        }
                    }
                }
                if (callee.kind == VAL_NIL && vm->method_hook) {
                    if (vm->method_hook(vm, obj, name, args, argc, &S[dst], NULL)) {
                        if (heap_args) free(heap_args);
                        f->ip = ip;
                        break;
                    }
                    vm_runtime_error(vm, line, "cannot call method '%s' on this value", name);
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    if (heap_args) free(heap_args);
                    continue;
                }
            } else if (op == BC_CALL_SUPER || op == BC_SUPER_INIT) {
                const char *name = f->mod_bc->consts[namek].s;
                Value self_val = S[0];
                if (self_val.kind != VAL_OBJ || self_val.as.o->kind != OBJ_INSTANCE) {
                    vm_runtime_error(vm, line, "'super' used outside of a class method");
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    if (heap_args) free(heap_args);
                    continue;
                }
                ObjClass *cls = ((ObjInstance *)self_val.as.o)->cls;
                ObjClass *sup = cls->super;
                if (!sup) {
                    vm_runtime_error(vm, line, "class '%s' has no super class", cls->name);
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    if (heap_args) free(heap_args);
                    continue;
                }
                ObjFn *m = class_find_method(sup, name);
                if (!m && op == BC_SUPER_INIT) m = class_find_method(sup, "init");
                if (!m) {
                    vm_runtime_error(vm, line, "super class has no method '%s'", name);
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    if (heap_args) free(heap_args);
                    continue;
                }
                callee = val_obj((Obj *)m);
                self_v = self_val;
                if (op == BC_SUPER_INIT) {
                    /* result goes to scratch; self stays intact */
                    if (m->fn->is_async) {
                        Value fut = create_task_for_fn(vm, m, self_v, args, argc);
                        (void)fut;
                    } else {
                        Frame *nf = frame_for_fn(vm, m, f);
                        nf->upvals = m->up;
                        nf->slots[0] = self_v;
                        for (int i = 0; i < argc && i + 1 < m->fn->nslots; i++)
                            vm_write_value(vm, &nf->slots[1 + i], args[i]);
                        nf->ret_slot = &vm->scratch;
                        t->frame = nf;
                    }
                    if (heap_args) free(heap_args);
                    continue;
                }
            }

            /* unified call to `callee` */
            if (callee.kind == VAL_OBJ && callee.as.o->kind == OBJ_FN) {
                ObjFn *m = (ObjFn *)callee.as.o;
                if (m->fn->is_async) {
                    Value fut = create_task_for_fn(vm, m, self_v, args, argc);
                    vm_write_value(vm, &S[dst], fut);
                } else {
                    Frame *nf = frame_for_fn(vm, m, f);
                    nf->upvals = m->up;
                    nf->slots[0] = self_v;
                    for (int i = 0; i < argc && i + 1 < m->fn->nslots; i++)
                        vm_write_value(vm, &nf->slots[1 + i], args[i]);
                    nf->ret_slot = &S[dst];
                    t->frame = nf;
                }
            } else if (callee.kind == VAL_OBJ && callee.as.o->kind == OBJ_NATIVE) {
                ObjNative *n = (ObjNative *)callee.as.o;
                Value *argv = args;
                int na = argc;
                Value *with_self = NULL;
                if (self_v.kind != VAL_NIL) {
                    with_self = xmalloc(sizeof(Value) * (size_t)(argc + 1));
                    with_self[0] = self_v;
                    for (int i = 0; i < argc; i++) with_self[1 + i] = args[i];
                    argv = with_self;
                    na = argc + 1;
                }
                Value r = n->fn(vm, n, argv, na);
                free(with_self);
                if (vm->native_throw_flag) {
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    if (heap_args) free(heap_args);
                    continue;
                }
                vm_write_value(vm, &S[dst], r);
            } else if (callee.kind == VAL_OBJ && callee.as.o->kind == OBJ_BOUND) {
                ObjBound *bnd = (ObjBound *)callee.as.o;
                if (bnd->method->kind == OBJ_FN) {
                    ObjFn *m = (ObjFn *)bnd->method;
                    if (m->fn->is_async) {
                        Value fut = create_task_for_fn(vm, m, bnd->recv, args, argc);
                        vm_write_value(vm, &S[dst], fut);
                    } else {
                        Frame *nf = frame_for_fn(vm, m, f);
                        nf->upvals = m->up;
                        nf->slots[0] = bnd->recv;
                        for (int i = 0; i < argc && i + 1 < m->fn->nslots; i++)
                            vm_write_value(vm, &nf->slots[1 + i], args[i]);
                        nf->ret_slot = &S[dst];
                        t->frame = nf;
                    }
                } else if (bnd->method->kind == OBJ_NATIVE) {
                    ObjNative *n = (ObjNative *)bnd->method;
                    Value *with_self = xmalloc(sizeof(Value) * (size_t)(argc + 1));
                    with_self[0] = bnd->recv;
                    for (int i = 0; i < argc; i++) with_self[1 + i] = args[i];
                    Value r = n->fn(vm, n, with_self, argc + 1);
                    free(with_self);
                    if (vm->native_throw_flag) {
                        Value exc = vm->native_thrown;
                        vm->native_throw_flag = false;
                        vm_do_throw(vm, t, exc);
                        if (heap_args) free(heap_args);
                        continue;
                    }
                    vm_write_value(vm, &S[dst], r);
                }
            } else {
                vm_runtime_error(vm, line, "value is not callable");
                Value exc = vm->native_thrown;
                vm->native_throw_flag = false;
                vm_do_throw(vm, t, exc);
                if (heap_args) free(heap_args);
                continue;
            }
            if (heap_args) free(heap_args);
            continue; /* re-read frame (may have changed) */
        }
        case BC_RETURN: {
            u16 a;
            NEXT_U16(a);
            f->ip = ip;
            u8 *new_ip = NULL;
            Frame *nf = f;
            do_return(vm, t, &nf, &new_ip, S[a]);
            if (!nf) {
                if (t->state == T_FAILED) return EXEC_FAILED;
                return EXEC_DONE;
            }
            continue;
        }
        case BC_CLOSURE: {
            u16 dst, fidx;
            u8 nup;
            NEXT_U16(dst); NEXT_U16(fidx);
            nup = *ip++;
            BcFn *bf = f->mod_bc->fns[fidx];
            ObjFn *clo = vm_new_fn(vm, bf, f->mod_env);
            for (int i = 0; i < nup; i++) {
                u8 instack = *ip++;
                u16 idx;
                NEXT_U16(idx);
                if (instack) clo->up[i] = capture_upval(vm, t, &S[idx]);
                else clo->up[i] = f->upvals ? f->upvals[idx] : NULL;
            }
            S[dst] = val_obj((Obj *)clo);
            break;
        }
        case BC_LOAD_UPVAL: {
            u16 dst, idx;
            NEXT_U16(dst); NEXT_U16(idx);
            S[dst] = f->upvals && f->upvals[idx] && f->upvals[idx]->loc
                         ? *f->upvals[idx]->loc
                         : (f->upvals && f->upvals[idx] ? f->upvals[idx]->closed : val_nil());
            break;
        }
        case BC_STORE_UPVAL: {
            u16 idx, src;
            NEXT_U16(idx); NEXT_U16(src);
            if (f->upvals && f->upvals[idx] && f->upvals[idx]->loc)
                vm_write_value(vm, f->upvals[idx]->loc, S[src]);
            break;
        }
        case BC_CLOSE_UPVAL: {
            u16 slot;
            NEXT_U16(slot);
            ObjUpval **p = &t->open_upvals;
            while (*p) {
                ObjUpval *u = *p;
                if (u->loc == &S[slot]) {
                    u->closed = *u->loc;
                    u->loc = &u->closed;
                    *p = u->open_next;
                    break;
                }
                p = &u->open_next;
            }
            break;
        }
        case BC_NEW_ARRAY: {
            u16 dst, argc;
            NEXT_U16(dst); NEXT_U16(argc);
            ObjArray *arr = vm_new_array(vm, argc);
            for (int i = 0; i < argc; i++) {
                u16 r;
                NEXT_U16(r);
                vm_array_push(vm, arr, S[r]);
            }
            S[dst] = val_obj((Obj *)arr);
            break;
        }
        case BC_NEW_MAP: {
            u16 dst, argc;
            NEXT_U16(dst); NEXT_U16(argc);
            ObjMap *m = vm_new_map(vm);
            for (int i = 0; i < argc; i++) {
                u16 keyk, valr;
                NEXT_U16(keyk); NEXT_U16(valr);
                Value kv = val_obj((Obj *)vm_new_string_from(vm, f->mod_bc->consts[keyk].s));
                vm_map_set(vm, m, kv, S[valr]);
            }
            S[dst] = val_obj((Obj *)m);
            break;
        }
        case BC_INDEX_GET: {
            u16 dst, obj, idx;
            NEXT_U16(dst); NEXT_U16(obj); NEXT_U16(idx);
            Value o = S[obj], ix = S[idx];
            int line = (int)bc_line_for(fn, (u32)(ip - fn->code));
            if (o.kind == VAL_OBJ) {
                Obj *oo = o.as.o;
                if (oo->kind == OBJ_ARRAY) {
                    ObjArray *arr = (ObjArray *)oo;
                    if (ix.kind != VAL_INT || ix.as.i < 0 || ix.as.i >= arr->len) {
                        vm_runtime_error(vm, line, "array index %s out of bounds (length %d)",
                                         ix.kind == VAL_INT ? "value" : "type", arr->len);
                        Value exc = vm->native_thrown;
                        vm->native_throw_flag = false;
                        vm_do_throw(vm, t, exc);
                        continue;
                    }
                    S[dst] = arr->items[ix.as.i];
                } else if (oo->kind == OBJ_MAP) {
                    Value v;
                    if (!vm_map_get((ObjMap *)oo, ix, &v)) {
                        char *ks = val_to_string(vm, ix);
                        vm_runtime_error(vm, line, "key '%s' not found", ks);
                        free(ks);
                        Value exc = vm->native_thrown;
                        vm->native_throw_flag = false;
                        vm_do_throw(vm, t, exc);
                        continue;
                    }
                    S[dst] = v;
                } else if (oo->kind == OBJ_STRING) {
                    ObjString *s = (ObjString *)oo;
                    if (ix.kind != VAL_INT || ix.as.i < 0 || ix.as.i >= s->len) {
                        vm_runtime_error(vm, line, "string index out of bounds");
                        Value exc = vm->native_thrown;
                        vm->native_throw_flag = false;
                        vm_do_throw(vm, t, exc);
                        continue;
                    }
                    S[dst] = val_obj((Obj *)vm_new_string(vm, s->chars + ix.as.i, 1));
                } else {
                    vm_runtime_error(vm, line, "cannot index this value");
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    continue;
                }
            } else {
                vm_runtime_error(vm, line, "cannot index nil");
                Value exc = vm->native_thrown;
                vm->native_throw_flag = false;
                vm_do_throw(vm, t, exc);
                continue;
            }
            break;
        }
        case BC_INDEX_SET: {
            u16 obj, idx, src;
            NEXT_U16(obj); NEXT_U16(idx); NEXT_U16(src);
            Value o = S[obj], ix = S[idx];
            int line = (int)bc_line_for(fn, (u32)(ip - fn->code));
            if (o.kind == VAL_OBJ && o.as.o->kind == OBJ_ARRAY) {
                ObjArray *arr = (ObjArray *)o.as.o;
                if (ix.kind != VAL_INT || ix.as.i < 0 || ix.as.i >= arr->len) {
                    vm_runtime_error(vm, line, "array index out of bounds (length %d)", arr->len);
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    continue;
                }
                vm_write_value(vm, &arr->items[ix.as.i], S[src]);
            } else if (o.kind == VAL_OBJ && o.as.o->kind == OBJ_MAP) {
                vm_map_set(vm, (ObjMap *)o.as.o, ix, S[src]);
            } else {
                vm_runtime_error(vm, line, "cannot index-assign this value");
                Value exc = vm->native_thrown;
                vm->native_throw_flag = false;
                vm_do_throw(vm, t, exc);
                continue;
            }
            break;
        }
        case BC_PROP_GET: {
            u16 dst, obj, k;
            NEXT_U16(dst); NEXT_U16(obj); NEXT_U16(k);
            const char *name = f->mod_bc->consts[k].s;
            Value o = S[obj];
            int line = (int)bc_line_for(fn, (u32)(ip - fn->code));
            if (o.kind == VAL_OBJ && o.as.o->kind == OBJ_INSTANCE) {
                ObjInstance *inst = (ObjInstance *)o.as.o;
                int fi = class_field_index(inst->cls, name);
                if (fi >= 0) {
                    S[dst] = inst->fields[fi];
                    break;
                }
                ObjFn *m = class_find_method(inst->cls, name);
                if (m) {
                    ObjBound *bnd = xmalloc(sizeof(ObjBound));
                    memset(bnd, 0, sizeof(ObjBound));
                    bnd->obj.kind = OBJ_BOUND;
                    bnd->obj.next = NULL;
                    bnd->obj.marked = false;
                    /* register the bound object with the GC */
                    bnd->recv = o;
                    bnd->method = (Obj *)m;
                    bnd->obj.next = vm->objects;
                    vm->objects = (Obj *)bnd;
                    vm->bytes_allocated += sizeof(ObjBound);
                    S[dst] = val_obj((Obj *)bnd);
                    break;
                }
                vm_runtime_error(vm, line, "class '%s' has no field or method '%s'",
                                 inst->cls->name, name);
            } else if (o.kind == VAL_OBJ && o.as.o->kind == OBJ_MODULE) {
                Value v;
                if (env_get(&((ObjModule *)o.as.o)->globals, name, &v)) S[dst] = v;
                else {
                    vm_runtime_error(vm, line, "module '%s' has no member '%s'",
                                     ((ObjModule *)o.as.o)->name, name);
                }
            } else if (o.kind == VAL_OBJ &&
                       (o.as.o->kind == OBJ_ARRAY || o.as.o->kind == OBJ_STRING ||
                        o.as.o->kind == OBJ_MAP || o.as.o->kind == OBJ_RANGE)) {
                /* builtin method as value: create a bound native */
                if (natives_is_builtin_method(o, name)) {
                    ObjNative *n = xmalloc(sizeof(ObjNative));
                    memset(n, 0, sizeof(ObjNative));
                    n->obj.kind = OBJ_NATIVE;
                    n->obj.next = vm->objects;
                    vm->objects = (Obj *)n;
                    vm->bytes_allocated += sizeof(ObjNative);
                    n->name = name;
                    extern Value natives_bound_dispatch(VM *vm, ObjNative *self, Value *args, int argc);
                    n->fn = natives_bound_dispatch;
                    n->arity = -1;
                    n->variadic = true;
                    S[dst] = val_obj((Obj *)n);
                    /* wrap in bound so recv arrives: easier: store recv via
                       ObjBound with this native */
                    ObjBound *bnd = xmalloc(sizeof(ObjBound));
                    memset(bnd, 0, sizeof(ObjBound));
                    bnd->obj.kind = OBJ_BOUND;
                    bnd->obj.next = vm->objects;
                    vm->objects = (Obj *)bnd;
                    vm->bytes_allocated += sizeof(ObjBound);
                    bnd->recv = o;
                    bnd->method = (Obj *)n;
                    S[dst] = val_obj((Obj *)bnd);
                    break;
                }
                vm_runtime_error(vm, line, "no property '%s'", name);
            } else if (o.kind == VAL_OBJ && vm->prop_hook) {
                Value out;
                if (vm->prop_hook(vm, o, name, &out)) {
                    S[dst] = out;
                    break;
                }
                vm_runtime_error(vm, line, "no property '%s'", name);
            } else {
                vm_runtime_error(vm, line, "cannot read property '%s' from this value", name);
            }
            if (vm->native_throw_flag) {
                Value exc = vm->native_thrown;
                vm->native_throw_flag = false;
                vm_do_throw(vm, t, exc);
                continue;
            }
            break;
        }
        case BC_PROP_SET: {
            u16 obj, k, src;
            NEXT_U16(obj); NEXT_U16(k); NEXT_U16(src);
            const char *name = f->mod_bc->consts[k].s;
            Value o = S[obj];
            int line = (int)bc_line_for(fn, (u32)(ip - fn->code));
            if (o.kind == VAL_OBJ && o.as.o->kind == OBJ_INSTANCE) {
                ObjInstance *inst = (ObjInstance *)o.as.o;
                int fi = class_field_index(inst->cls, name);
                if (getenv("FARX_DEBUG"))
                    fprintf(stderr, "[propset] cls=%s field=%s fi=%d fcount=%d\n",
                            inst->cls->name, name, fi, inst->cls->field_count);
                if (fi >= 0 && fi < inst->cls->field_count) vm_write_value(vm, &inst->fields[fi], S[src]);
                else {
                    vm_runtime_error(vm, line, "class '%s' has no field '%s'",
                                     inst->cls->name, name);
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    continue;
                }
            } else if (o.kind == VAL_OBJ && vm->prop_set_hook) {
                if (!vm->prop_set_hook(vm, o, name, S[src])) {
                    vm_runtime_error(vm, line, "no property '%s'", name);
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    continue;
                }
            } else {
                vm_runtime_error(vm, line, "cannot set property '%s'", name);
                Value exc = vm->native_thrown;
                vm->native_throw_flag = false;
                vm_do_throw(vm, t, exc);
                continue;
            }
            break;
        }
        case BC_CLASS_DEF: {
            u16 dst, idx;
            NEXT_U16(dst); NEXT_U16(idx);
            BcClass *bc = f->mod_bc->classes[idx];
            ObjClass *super = NULL;
            if (bc->super_name) {
                Value sv;
                if (env_get(&f->mod_env->globals, bc->super_name, &sv) &&
                    sv.kind == VAL_OBJ && sv.as.o->kind == OBJ_CLASS)
                    super = (ObjClass *)sv.as.o;
                else {
                    vm_runtime_error(vm, (int)bc_line_for(fn, (u32)(ip - fn->code)),
                                     "unknown super class '%s'", bc->super_name);
                    Value exc = vm->native_thrown;
                    vm->native_throw_flag = false;
                    vm_do_throw(vm, t, exc);
                    continue;
                }
            }
            ObjClass *cls = vm_new_class(vm, bc->name, bc->is_struct);
            cls->super = super;
            int base = super ? super->field_count : 0;
            int total = base + bc->field_count;
            cls->field_count = total;
            cls->field_names = xmalloc(sizeof(char *) * (size_t)(total ? total : 1));
            cls->field_defaults = xmalloc(sizeof(BcFn *) * (size_t)(total ? total : 1));
            int w = 0;
            if (super)
                for (int i = 0; i < super->field_count; i++) {
                    cls->field_names[w] = super->field_names[i];
                    cls->field_defaults[w] = super->field_defaults[i];
                    w++;
                }
            for (int i = 0; i < bc->field_count; i++) {
                cls->field_names[w] = bc->field_names[i];
                cls->field_defaults[w] = bc->field_default_fn[i] >= 0
                                             ? f->mod_bc->fns[bc->field_default_fn[i]]
                                             : NULL;
                w++;
            }
            cls->method_count = bc->method_count;
            cls->method_names = xmalloc(sizeof(char *) * (size_t)(bc->method_count ? bc->method_count : 1));
            cls->methods = xmalloc(sizeof(ObjFn *) * (size_t)(bc->method_count ? bc->method_count : 1));
            for (int i = 0; i < bc->method_count; i++) {
                cls->method_names[i] = bc->method_names[i];
                cls->methods[i] = vm_new_fn(vm, f->mod_bc->fns[bc->method_fns[i]], f->mod_env);
            }
            S[dst] = val_obj((Obj *)cls);
            break;
        }
        case BC_NEW_INSTANCE: case BC_NEW_STRUCT: {
            u16 dst, cidx, argc;
            NEXT_U16(dst); NEXT_U16(cidx); NEXT_U16(argc);
            Value argv[32];
            Value *args = argv;
            Value *heap_args = NULL;
            if (argc > 32) {
                heap_args = xmalloc(sizeof(Value) * (size_t)argc);
                args = heap_args;
            }
            for (int i = 0; i < argc; i++) {
                u16 r;
                NEXT_U16(r);
                args[i] = S[r];
                if (getenv("FARX_DEBUG"))
                    fprintf(stderr, "[new] arg%d = reg r%d kind=%d\n", i, r, args[i].kind);
            }
            int line = (int)bc_line_for(fn, (u32)(ip - fn->code));
            f->ip = ip;

            ObjClass *cls = NULL;
            Value cv;
            /* find the class value in module env by BcClass name */
            const char *cname = f->mod_bc->classes[cidx]->name;
            if (env_get(&f->mod_env->globals, cname, &cv) &&
                cv.kind == VAL_OBJ && cv.as.o->kind == OBJ_CLASS)
                cls = (ObjClass *)cv.as.o;
            if (!cls) {
                vm_runtime_error(vm, line, "class '%s' is not defined yet", cname);
                Value exc = vm->native_thrown;
                vm->native_throw_flag = false;
                vm_do_throw(vm, t, exc);
                if (heap_args) free(heap_args);
                continue;
            }

            ObjInstance *inst = vm_new_instance(vm, cls);
            S[dst] = val_obj((Obj *)inst);
            /* evaluate field defaults */
            for (int i = 0; i < cls->field_count; i++) {
                if (cls->field_defaults[i]) {
                    BcFn *dfl = cls->field_defaults[i];
                    Value dfn = val_obj((Obj *)vm_new_fn(vm, dfl, f->mod_env));
                    Value r = vm_run_sync(vm, dfn, NULL, 0);
                    vm_write_value(vm, &inst->fields[i], r);
                }
            }
            /* find init (own or inherited) */
            ObjFn *init = class_find_method(cls, "init");
            if (init && !cls->is_struct) {
                Frame *nf = frame_for_fn(vm, init, f);
                nf->upvals = init->up;
                nf->slots[0] = S[dst];
                for (int i = 0; i < argc && i + 1 < init->fn->nslots; i++)
                    vm_write_value(vm, &nf->slots[1 + i], args[i]);
                nf->ret_slot = &S[dst];
                nf->ctor_dst = &S[dst];
                t->frame = nf;
            } else {
                /* positional args to fields without defaults (whole chain) */
                int ai = 0;
                for (int i = 0; i < cls->field_count && ai < argc; i++) {
                    if (cls->field_defaults[i]) continue;
                    vm_write_value(vm, &inst->fields[i], args[ai]);
                    ai++;
                }
            }
            if (heap_args) free(heap_args);
            continue;
        }
        case BC_RANGE: {
            u16 dst, lo, hi;
            u8 incl;
            NEXT_U16(dst); NEXT_U16(lo); NEXT_U16(hi);
            incl = *ip++;
            S[dst] = val_obj((Obj *)vm_new_range(vm, S[lo].kind == VAL_INT ? S[lo].as.i : 0,
                                                 S[hi].kind == VAL_INT ? S[hi].as.i : 0,
                                                 incl == 1));
            break;
        }
        case BC_THROW: {
            u16 a;
            NEXT_U16(a);
            f->ip = ip;
            vm_do_throw(vm, t, S[a]);
            continue;
        }
        case BC_RETHROW: {
            f->ip = ip;
            vm_do_throw(vm, t, vm->current_exc);
            continue;
        }
        case BC_TRY_ENTER: {
            i32 off;
            u8 kind;
            u16 errslot;
            u8 *op_start = ip - 1;
            NEXT_I32(off);
            kind = *ip++;
            NEXT_U16(errslot);
            if (f->try_top >= f->try_cap) {
                f->try_cap = f->try_cap ? f->try_cap * 2 : 4;
                f->tries = xrealloc(f->tries, sizeof(TryEntry) * (size_t)f->try_cap);
            }
            f->tries[f->try_top].handler_ip = op_start + off;
            f->tries[f->try_top].kind = kind;
            f->tries[f->try_top].err_slot = errslot;
            f->try_top++;
            break;
        }
        case BC_TRY_EXIT: {
            if (f->try_top > 0) f->try_top--;
            break;
        }
        case BC_FINALLY_RESUME: {
            int pk = f->pending_kind;
            if (pk == 0) {
                /* normal completion: the FINALLY region is done */
                if (f->try_top > 0 && f->tries[f->try_top - 1].kind == BC_TRY_FINALLY)
                    f->try_top--;
                break;
            }
            f->pending_kind = 0;
            if (pk == 1) {
                Value v = f->pending_val;
                f->ip = ip;
                u8 *new_ip = NULL;
                Frame *nf = f;
                do_return(vm, t, &nf, &new_ip, v);
                if (!nf) return t->state == T_FAILED ? EXEC_FAILED : EXEC_DONE;
                continue;
            } else if (pk == 2 || pk == 3) {
                ip = f->pending_ip;
                break;
            } else if (pk == 4) {
                Value exc = f->pending_val;
                f->ip = ip;
                vm_do_throw(vm, t, exc);
                continue;
            }
            break;
        }
        case BC_BREAK: case BC_CONTINUE: {
            i32 off;
            u8 *op_start = ip - 1;
            NEXT_I32(off);
            u8 *target = op_start + off;
            if (f->try_top > 0 && f->tries[f->try_top - 1].kind == BC_TRY_FINALLY) {
                f->pending_kind = op == BC_BREAK ? 2 : 3;
                f->pending_ip = target;
                f->ip = f->tries[--f->try_top].handler_ip;
                break;
            }
            ip = target;
            break;
        }
        case BC_FOR_INIT: {
            u16 iter, src;
            NEXT_U16(iter); NEXT_U16(src);
            S[iter] = val_obj((Obj *)vm_new_iter(vm, S[src]));
            break;
        }
        case BC_FOR_NEXT: {
            u16 iter, dst;
            i32 body_off, end_off;
            u8 *op_start = ip - 1;
            NEXT_U16(iter); NEXT_U16(dst);
            NEXT_I32(body_off);
            NEXT_I32(end_off);
            ObjIter *it = (ObjIter *)S[iter].as.o;
            bool has = false;
            Value item = val_nil();
            if (it->coll.kind == VAL_OBJ) {
                Obj *o = it->coll.as.o;
                if (o->kind == OBJ_ARRAY) {
                    ObjArray *arr = (ObjArray *)o;
                    if (it->pos < arr->len) { item = arr->items[it->pos++]; has = true; }
                } else if (o->kind == OBJ_RANGE) {
                    ObjRange *r = (ObjRange *)o;
                    i64 cur = r->lo + it->pos;
                    if (r->inc ? cur <= r->hi : cur < r->hi) {
                        item = val_int(cur);
                        it->pos++;
                        has = true;
                    }
                } else if (o->kind == OBJ_STRING) {
                    ObjString *s = (ObjString *)o;
                    if (it->pos < s->len) {
                        int ch_len = 1;
                        u8 c = (u8)s->chars[it->pos];
                        if (c >= 0xF0) ch_len = 4;
                        else if (c >= 0xE0) ch_len = 3;
                        else if (c >= 0xC0) ch_len = 2;
                        if (it->pos + ch_len > s->len) ch_len = 1;
                        item = val_obj((Obj *)vm_new_string(vm, s->chars + it->pos, ch_len));
                        it->pos += ch_len;
                        has = true;
                    }
                }
            }
            if (has) {
                S[dst] = item;
                ip = op_start + body_off;
            } else {
                ip = op_start + end_off;
            }
            break;
        }
        case BC_ARR_REST: {
            u16 dst, src, start;
            NEXT_U16(dst); NEXT_U16(src); NEXT_U16(start);
            ObjArray *orig = (ObjArray *)S[src].as.o;
            int n = orig->len > start ? orig->len - start : 0;
            ObjArray *r = vm_new_array(vm, n);
            for (int i = start; i < orig->len; i++) vm_array_push(vm, r, orig->items[i]);
            S[dst] = val_obj((Obj *)r);
            break;
        }
        case BC_IMPORT: {
            u16 dst, k;
            NEXT_U16(dst); NEXT_U16(k);
            const char *name = f->mod_bc->consts[k].s;
            ObjModule *mod = vm_find_module(vm, name);
            if (mod == f->mod_env) mod = NULL; /* never self-import */
            if (!mod && vm->import_hook)
                mod = vm->import_hook(vm, name,
                                      f->mod_bc->file ? f->mod_bc->file : ".");
            if (!mod) {
                vm_runtime_error(vm, (int)bc_line_for(fn, (u32)(ip - fn->code)),
                                 "module '%s' not found", name);
                Value exc = vm->native_thrown;
                vm->native_throw_flag = false;
                vm_do_throw(vm, t, exc);
                continue;
            }
            S[dst] = val_obj((Obj *)mod);
            break;
        }
        case BC_AWAIT: {
            u16 dst, a;
            NEXT_U16(dst); NEXT_U16(a);
            Value v = S[a];
            if (v.kind == VAL_OBJ && v.as.o->kind == OBJ_FUTURE) {
                ObjFuture *fut = (ObjFuture *)v.as.o;
                if (getenv("FARX_DEBUG")) {
                    char *dbg = val_to_string(vm, fut->result);
                    fprintf(stderr, "[await] fut=%p done=%d failed=%d result=%s\n", (void*)fut, fut->done, fut->failed, dbg);
                    free(dbg);
                }
                if (fut->done) {
                    if (fut->failed) {
                        f->ip = ip;
                        vm_do_throw(vm, t, fut->result);
                        continue;
                    }
                    S[dst] = fut->result;
                } else {
                    /* suspend */
                    f->ip = op_start; /* re-execute on resume */
                    t->state = T_WAITING;
                    t->waiting_on = fut;
                    if (fut->waiter_count >= fut->waiter_cap) {
                        fut->waiter_cap = fut->waiter_cap ? fut->waiter_cap * 2 : 4;
                        fut->waiters = xrealloc(fut->waiters, sizeof(Task *) * (size_t)fut->waiter_cap);
                    }
                    fut->waiters[fut->waiter_count++] = t;
                    return EXEC_SUSPENDED;
                }
            } else {
                S[dst] = v; /* await on non-future passes through */
            }
            break;
        }
        default:
            vm_runtime_error(vm, 0, "invalid opcode %d in fn '%s' at offset %zu (len %d)",
                             op, fn->name, (size_t)(ip - 1 - fn->code), fn->code_len);
            Value exc = vm->native_thrown;
            vm->native_throw_flag = false;
            vm_do_throw(vm, t, exc);
            continue;
        }

        /* write back ip for straight-line ops */
        f->ip = ip;
    }
}

/* ------------------------------------------------------------------ */
/* Synchronous nested execution (field defaults etc.).                 */
/* ------------------------------------------------------------------ */
Value vm_run_sync(VM *vm, Value fnval, Value *args, int argc) {
    g_active_vm = vm;
    if (fnval.kind != VAL_OBJ || fnval.as.o->kind != OBJ_FN) return val_nil();
    ObjFn *fn = (ObjFn *)fnval.as.o;
    if (fn->fn->is_async) {
        vm_runtime_error(vm, 0, "async function used in a synchronous context");
        vm->native_throw_flag = true;
        return val_nil();
    }
    Task *t = xmalloc(sizeof(Task));
    memset(t, 0, sizeof(Task));
    t->id = vm->next_task_id++;
    Frame *f = frame_for_fn(vm, fn, NULL);
    f->slots[0] = val_nil();
    for (int i = 0; i < argc && i + 1 < fn->fn->nslots; i++)
        vm_write_value(vm, &f->slots[1 + i], args[i]);
    t->frame = f;
    all_tasks_add(vm, t);
    for (;;) {
        ExecStatus st = vm_exec(t);
        if (st == EXEC_DONE) break;
        if (st == EXEC_FAILED) break;
        if (st == EXEC_SUSPENDED) {
            vm_runtime_error(vm, 0, "await is not allowed in this context");
            vm->native_throw_flag = true;
            break;
        }
    }
    all_tasks_remove(vm, t);
    Value r = t->has_result ? t->result : val_nil();
    bool failed = t->state == T_FAILED;
    free(t);
    if (failed) {
        vm->native_throw_flag = true;
        vm->native_thrown = vm->current_exc;
    }
    return r;
}

/* ------------------------------------------------------------------ */
/* The scheduler / program entry.                                      */
/* ------------------------------------------------------------------ */
static Task *new_task(VM *vm, ObjFn *fn, Value self, Value *args, int argc) {
    Task *t = xmalloc(sizeof(Task));
    memset(t, 0, sizeof(Task));
    t->id = vm->next_task_id++;
    Frame *f = frame_for_fn(vm, fn, NULL);
    f->slots[0] = self;
    for (int i = 0; i < argc && i + 1 < fn->fn->nslots; i++)
        vm_write_value(vm, &f->slots[1 + i], args[i]);
    t->frame = f;
    all_tasks_add(vm, t);
    return t;
}

int vm_run_module(VM *vm, BcModule *m, int argc, char **argv) {
    g_active_vm = vm;
    (void)argc;
    (void)argv;

    ObjModule *mod = vm_new_module(vm, m->module_name);
    mod->bc = m;
    vm->main_module = mod;
    vm_register_module(vm, mod);
    extern void natives_install_builtins(VM *vm, ObjModule *mod);
    natives_install_builtins(vm, mod);

    ObjFn *initfn = vm_new_fn(vm, m->fns[0], mod);
    Task *main_task = new_task(vm, initfn, val_nil(), NULL, 0);
    vm->main_task = main_task;
    task_push(vm, main_task);

    for (;;) {
        if (!vm->ready_head) {
            bool alive = false;
            for (Task *t = vm->all_tasks; t; t = t->allnext)
                if (t->state != T_DONE && t->state != T_FAILED) { alive = true; break; }
            if (!alive) break;

            double now = mono_ms();
            double timeout = 100.0; /* default poll cap */
            if (vm->timer_count > 0) {
                double min_at = vm->timers[0].at;
                for (int i = 1; i < vm->timer_count; i++)
                    if (vm->timers[i].at < min_at) min_at = vm->timers[i].at;
                double dt = min_at - now;
                timeout = dt > 0 ? dt : 0;
            }
            if (vm->poll_hook) vm->poll_hook(vm, (int)timeout);

            /* fire timers */
            now = mono_ms();
            for (int i = 0; i < vm->timer_count;) {
                if (vm->timers[i].at <= now) {
                    vm_resolve_future(vm, vm->timers[i].fut, val_nil());
                    vm->timers[i] = vm->timers[--vm->timer_count];
                } else i++;
            }

            if (!vm->ready_head) {
                if (vm->pending_io > 0 || vm->timer_count > 0) continue;
                /* deadlock: waiting tasks with nothing to wake them */
                int waiting = 0;
                for (Task *t = vm->all_tasks; t; t = t->allnext)
                    if (t->state == T_WAITING) waiting++;
                if (waiting > 0) {
                    vm->has_uncaught = true;
                    vm->thrown = val_obj((Obj *)vm_new_string_from(
                        vm, "deadlock: task(s) waiting on futures that can never resolve"));
                    vm->exit_code = 70;
                }
                break;
            }
            continue;
        }

        Task *t = task_pop(vm);
        if (!t) break;
        if (t->state == T_DONE || t->state == T_FAILED) continue;

        ExecStatus st = vm_exec(t);

        if (st == EXEC_DONE) {
            ObjFuture *sf = spawn_future_of(t);
            if (sf) {
                if (getenv("FARX_DEBUG")) {
                    char *dbg = val_to_string(vm, t->has_result ? t->result : val_nil());
                    fprintf(stderr, "[task %d done] fut=%p has_result=%d result=%s\n", t->id, (void*)sf, t->has_result, dbg);
                    free(dbg);
                }
                vm_resolve_future(vm, sf, t->has_result ? t->result : val_nil());
                spawn_forget(t);
            }
            if (t == vm->main_task && !vm->main_scheduled) {
                vm->main_scheduled = true;
                Value mv;
                if (env_get(&mod->globals, "main", &mv) &&
                    mv.kind == VAL_OBJ && mv.as.o->kind == OBJ_FN) {
                    Task *mt = new_task(vm, (ObjFn *)mv.as.o, val_nil(), NULL, 0);
                    task_push(vm, mt);
                }
            }
        } else if (st == EXEC_FAILED) {
            ObjFuture *sf = spawn_future_of(t);
            if (sf) {
                vm_fail_future(vm, sf, t->has_error ? t->error : val_nil());
                spawn_forget(t);
            }
            vm->exit_code = 70;
            if (t == vm->main_task) break;
            /* background task failure: keep running other tasks */
        }
        /* EXEC_SUSPENDED: task waits on a future */
    }

    if (vm->has_uncaught) {
        char *msg = val_to_string(vm, vm->thrown);
        fprintf(stderr, "Uncaught error: %s\n", msg);
        free(msg);
        if (vm->traceback.len > 0)
            fprintf(stderr, "Traceback:\n%s", vm->traceback.data);
        vm->exit_code = 70;
    }
    return vm->exit_code;
}
