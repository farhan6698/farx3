/*
 * Farx - Value constructors, built-in object operations, environments
 * and the mark-sweep garbage collector.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "vm.h"
#include <math.h>

/* ------------------------------------------------------------------ */
/* Raw allocation & GC bookkeeping.                                    */
/* ------------------------------------------------------------------ */
static Obj *alloc_obj(VM *vm, ObjKind kind, size_t size) {
    if (vm->bytes_allocated + size > vm->gc_threshold) vm_gc_collect(vm);
    Obj *o = xmalloc(size);
    memset(o, 0, size);
    o->kind = kind;
    o->marked = false;
    o->next = vm->objects;
    vm->objects = o;
    vm->bytes_allocated += size;
    return o;
}

/* ------------------------------------------------------------------ */
/* Constructors.                                                       */
/* ------------------------------------------------------------------ */
Value val_nil(void)  { Value v; v.kind = VAL_NIL;  v.as.o = NULL; return v; }
Value val_bool(bool b){ Value v; v.kind = VAL_BOOL; v.as.b = b; return v; }
Value val_int(i64 i) { Value v; v.kind = VAL_INT;  v.as.i = i; return v; }
Value val_float(f64 f){ Value v; v.kind = VAL_FLOAT; v.as.f = f; return v; }
Value val_obj(Obj *o){ Value v; v.kind = VAL_OBJ;  v.as.o = o; return v; }

ObjString *vm_new_string(VM *vm, const char *chars, int len) {
    ObjString *s = (ObjString *)alloc_obj(vm, OBJ_STRING, sizeof(ObjString));
    s->chars = xmalloc((size_t)len + 1);
    memcpy(s->chars, chars, (size_t)len);
    s->chars[len] = 0;
    s->len = len;
    s->hash = 5381;
    for (int i = 0; i < len; i++) s->hash = s->hash * 33 + (u8)chars[i];
    /* CRITICAL: the char buffer is the BULK of a string's memory. It must be
       accounted like the GC's free path does (sizeof(ObjString) + len + 1),
       otherwise programs that build big strings never trigger the GC and
       the process is killed by the OS instead of raising a clean error. */
    vm->bytes_allocated += (size_t)len + 1;
    return s;
}
ObjString *vm_new_string_from(VM *vm, const char *s) {
    return vm_new_string(vm, s, (int)strlen(s));
}
ObjArray *vm_new_array(VM *vm, int cap) {
    ObjArray *a = (ObjArray *)alloc_obj(vm, OBJ_ARRAY, sizeof(ObjArray));
    a->len = 0;
    a->cap = cap > 4 ? cap : 4;
    a->items = xmalloc(sizeof(Value) * (size_t)a->cap);
    vm->bytes_allocated += sizeof(Value) * (size_t)a->cap;
    return a;
}
ObjMap *vm_new_map(VM *vm) {
    ObjMap *m = (ObjMap *)alloc_obj(vm, OBJ_MAP, sizeof(ObjMap));
    m->cap = 8;
    /* CRITICAL: zero the entry array. Uninitialised memory would be read
       as live entries (state == 1) with garbage keys, corrupting every
       later insert/lookup. This was the root cause of the phantom
       duplicate-key bug. */
    m->ents = xmalloc(sizeof(MapEnt) * (size_t)m->cap);
    memset(m->ents, 0, sizeof(MapEnt) * (size_t)m->cap);
    vm->bytes_allocated += sizeof(MapEnt) * (size_t)m->cap;
    m->len = 0; m->tombs = 0;
    return m;
}
ObjRange *vm_new_range(VM *vm, i64 lo, i64 hi, bool inc) {
    ObjRange *r = (ObjRange *)alloc_obj(vm, OBJ_RANGE, sizeof(ObjRange));
    r->lo = lo; r->hi = hi; r->inc = inc;
    return r;
}
ObjIter *vm_new_iter(VM *vm, Value coll) {
    ObjIter *it = (ObjIter *)alloc_obj(vm, OBJ_ITER, sizeof(ObjIter));
    it->coll = coll;
    it->pos = 0;
    return it;
}
ObjFn *vm_new_fn(VM *vm, BcFn *fn, ObjModule *mod) {
    ObjFn *f = (ObjFn *)alloc_obj(vm, OBJ_FN, sizeof(ObjFn));
    f->fn = fn;
    f->mod = mod;
    if (fn->nupvals > 0) {
        f->up = xmalloc(sizeof(ObjUpval *) * (size_t)fn->nupvals);
        vm->bytes_allocated += sizeof(ObjUpval *) * (size_t)fn->nupvals;
        memset(f->up, 0, sizeof(ObjUpval *) * (size_t)fn->nupvals);
    }
    return f;
}
ObjNative *vm_new_native(VM *vm, const char *name, NativeFn fn, int arity, bool variadic) {
    ObjNative *n = (ObjNative *)alloc_obj(vm, OBJ_NATIVE, sizeof(ObjNative));
    n->name = name;
    n->fn = fn;
    n->arity = arity;
    n->variadic = variadic;
    return n;
}
ObjClass *vm_new_class(VM *vm, const char *name, bool is_struct) {
    ObjClass *c = (ObjClass *)alloc_obj(vm, OBJ_CLASS, sizeof(ObjClass));
    c->name = name;
    c->is_struct = is_struct;
    return c;
}
ObjInstance *vm_new_instance(VM *vm, ObjClass *cls) {
    ObjInstance *inst = (ObjInstance *)alloc_obj(vm, OBJ_INSTANCE, sizeof(ObjInstance));
    inst->cls = cls;
    inst->fields = xmalloc(sizeof(Value) * (size_t)(cls->field_count ? cls->field_count : 1));
    memset(inst->fields, 0, sizeof(Value) * (size_t)(cls->field_count ? cls->field_count : 1));
    vm->bytes_allocated += sizeof(Value) * (size_t)(cls->field_count ? cls->field_count : 1);
    for (int i = 0; i < cls->field_count; i++) inst->fields[i] = val_nil();
    return inst;
}
ObjModule *vm_new_module(VM *vm, const char *name) {
    ObjModule *m = (ObjModule *)alloc_obj(vm, OBJ_MODULE, sizeof(ObjModule));
    m->name = name;
    env_init(&m->globals);
    return m;
}
ObjFuture *vm_new_future(VM *vm) {
    ObjFuture *f = (ObjFuture *)alloc_obj(vm, OBJ_FUTURE, sizeof(ObjFuture));
    f->done = false;
    f->failed = false;
    f->result = val_nil();
    return f;
}
ObjUpval *vm_new_upval(VM *vm, Value *loc) {
    ObjUpval *u = (ObjUpval *)alloc_obj(vm, OBJ_UPVAL, sizeof(ObjUpval));
    u->loc = loc;
    u->closed = val_nil();
    return u;
}

/* ------------------------------------------------------------------ */
/* Value semantics.                                                    */
/* ------------------------------------------------------------------ */
bool val_truthy(Value v) {
    switch (v.kind) {
    case VAL_NIL: return false;
    case VAL_BOOL: return v.as.b;
    case VAL_INT: return v.as.i != 0;
    case VAL_FLOAT: return v.as.f != 0.0;
    case VAL_OBJ: return true;
    }
    return false;
}

static bool str_eq(ObjString *a, ObjString *b) {
    return a->len == b->len && a->hash == b->hash && memcmp(a->chars, b->chars, (size_t)a->len) == 0;
}

bool val_eq(Value a, Value b) {
    if (a.kind != b.kind) {
        /* numeric cross-type comparison */
        if (a.kind == VAL_INT && b.kind == VAL_FLOAT) return (f64)a.as.i == b.as.f;
        if (a.kind == VAL_FLOAT && b.kind == VAL_INT) return a.as.f == (f64)b.as.i;
        return false;
    }
    switch (a.kind) {
    case VAL_NIL: return true;
    case VAL_BOOL: return a.as.b == b.as.b;
    case VAL_INT: return a.as.i == b.as.i;
    case VAL_FLOAT: return a.as.f == b.as.f;
    case VAL_OBJ: {
        if (a.as.o->kind != b.as.o->kind) return false;
        switch (a.as.o->kind) {
        case OBJ_STRING: return str_eq((ObjString *)a.as.o, (ObjString *)b.as.o);
        case OBJ_INSTANCE: return a.as.o == b.as.o;
        case OBJ_CLASS: return a.as.o == b.as.o;
        case OBJ_FN: return a.as.o == b.as.o;
        case OBJ_RANGE: {
            ObjRange *x = (ObjRange *)a.as.o, *y = (ObjRange *)b.as.o;
            return x->lo == y->lo && x->hi == y->hi && x->inc == y->inc;
        }
        case OBJ_ARRAY: return a.as.o == b.as.o;
        case OBJ_MAP: return a.as.o == b.as.o;
        default: return a.as.o == b.as.o;
        }
    }
    }
    return false;
}

u32 val_hash(Value v) {
    switch (v.kind) {
    case VAL_NIL: return 0;
    case VAL_BOOL: return v.as.b ? 1 : 2;
    case VAL_INT: return (u32)(v.as.i * 2654435761u);
    case VAL_FLOAT: {
        u64 bits;
        memcpy(&bits, &v.as.f, 8);
        return (u32)(bits * 2654435761u);
    }
    case VAL_OBJ: {
        Obj *o = v.as.o;
        if (o->kind == OBJ_STRING) return ((ObjString *)o)->hash;
        return (u32)(uintptr_t)o * 2654435761u;
    }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Stringification.                                                    */
/* ------------------------------------------------------------------ */
static void str_append(StrBuf *sb, const char *s) { sb_append(sb, s); }

static void val_str_inner(VM *vm, Value v, StrBuf *sb, int depth);

static void obj_str(VM *vm, Obj *o, StrBuf *sb, int depth) {
    switch (o->kind) {
    case OBJ_STRING: str_append(sb, ((ObjString *)o)->chars); break;
    case OBJ_ARRAY: {
        ObjArray *a = (ObjArray *)o;
        str_append(sb, "[");
        for (int i = 0; i < a->len; i++) {
            if (i) str_append(sb, ", ");
            val_str_inner(vm, a->items[i], sb, depth + 1);
        }
        str_append(sb, "]");
        break;
    }
    case OBJ_MAP: {
        ObjMap *m = (ObjMap *)o;
        str_append(sb, "[");
        for (int i = 0; i < m->order_len; i++) {
            MapEnt *e = &m->ents[m->order[i]];
            if (e->state != 1) continue;
            if (i) str_append(sb, ", ");
            val_str_inner(vm, e->key, sb, depth + 1);
            str_append(sb, ": ");
            val_str_inner(vm, e->val, sb, depth + 1);
        }
        str_append(sb, "]");
        break;
    }
    case OBJ_RANGE: {
        ObjRange *r = (ObjRange *)o;
        sb_printf(sb, "%lld..%s%lld", (long long)r->lo, r->inc ? "=" : "", (long long)r->hi);
        break;
    }
    case OBJ_ITER: str_append(sb, "<iterator>"); break;
    case OBJ_UPVAL: str_append(sb, "<upvalue>"); break;
    case OBJ_FN: sb_printf(sb, "<fn %s>", ((ObjFn *)o)->fn->name); break;
    case OBJ_NATIVE: sb_printf(sb, "<native fn %s>", ((ObjNative *)o)->name); break;
    case OBJ_BOUND: str_append(sb, "<bound method>"); break;
    case OBJ_CLASS: sb_printf(sb, "<class %s>", ((ObjClass *)o)->name); break;
    case OBJ_INSTANCE: sb_printf(sb, "<%s instance>", ((ObjInstance *)o)->cls->name); break;
    case OBJ_MODULE: sb_printf(sb, "<module %s>", ((ObjModule *)o)->name); break;
    case OBJ_FUTURE: sb_printf(sb, "<future %s>", ((ObjFuture *)o)->done ? "done" : "pending"); break;
    }
}

static void val_str_inner(VM *vm, Value v, StrBuf *sb, int depth) {
    if (depth > 8) { str_append(sb, "..."); return; }
    switch (v.kind) {
    case VAL_NIL: str_append(sb, "nil"); break;
    case VAL_BOOL: str_append(sb, v.as.b ? "true" : "false"); break;
    case VAL_INT: sb_printf(sb, "%lld", (long long)v.as.i); break;
    case VAL_FLOAT: {
        f64 fv = v.as.f;
        if (fv == (i64)fv && fabs(fv) < 1e15 && !isinf(fv) && !isnan(fv))
            sb_printf(sb, "%lld.0", (long long)fv);
        else
            sb_printf(sb, "%g", fv);
        break;
    }
    case VAL_OBJ: obj_str(vm, v.as.o, sb, depth); break;
    }
}

char *val_to_string(VM *vm, Value v) {
    StrBuf sb;
    sb_init(&sb);
    val_str_inner(vm, v, &sb, 0);
    return xstrdup(sb.data ? sb.data : "");
}

void vm_print_value(VM *vm, FILE *out, Value v) {
    char *s = val_to_string(vm, v);
    fputs(s, out);
    free(s);
    (void)vm;
}

/* ------------------------------------------------------------------ */
/* Arrays and maps.                                                    */
/* ------------------------------------------------------------------ */
void vm_array_push(VM *vm, ObjArray *arr, Value v) {
    if (arr->len >= arr->cap) {
        int nc = arr->cap * 2;
        arr->items = xrealloc(arr->items, sizeof(Value) * (size_t)nc);
        vm->bytes_allocated += sizeof(Value) * (size_t)(nc - arr->cap);
        arr->cap = nc;
    }
    vm_write_value(vm, &arr->items[arr->len], v);
    arr->len++;
}

bool vm_map_set(VM *vm, ObjMap *m, Value key, Value val) {
    if (key.kind == VAL_NIL || key.kind == VAL_OBJ) {
        if (key.kind == VAL_OBJ && key.as.o->kind != OBJ_STRING) return false;
    }
    if (key.kind == VAL_FLOAT) return false; /* no float keys */
    u32 h = val_hash(key);
    if (m->len + m->tombs + 1 > m->cap * 3 / 4) {
        /* grow */
        int ncap = m->cap * 2;
        MapEnt *old = m->ents;
        int ocap = m->cap;
        m->ents = xmalloc(sizeof(MapEnt) * (size_t)ncap);
        vm->bytes_allocated += sizeof(MapEnt) * (size_t)(ncap - m->cap);
        memset(m->ents, 0, sizeof(MapEnt) * (size_t)ncap);
        m->cap = ncap;
        m->len = 0; m->tombs = 0;
        m->order_len = 0;
        for (int i = 0; i < ocap; i++) {
            if (old[i].state != 1) continue;
            u32 idx = old[i].hash % (u32)ncap;
            while (m->ents[idx].state == 1) idx = (idx + 1) % (u32)ncap;
            m->ents[idx] = old[i];
            m->ents[idx].state = 1;
            m->len++;
            if (m->order_len >= m->order_cap) {
                m->order_cap = m->order_cap ? m->order_cap * 2 : 8;
                m->order = xrealloc(m->order, sizeof(int) * (size_t)m->order_cap);
            }
            m->order[m->order_len++] = (int)idx;
        }
        free(old);
        vm->bytes_allocated -= sizeof(MapEnt) * (size_t)ocap;
    }
    u32 idx = h % (u32)m->cap;
    u32 start = idx;
    int tomb_idx = -1;
    do {
        MapEnt *e = &m->ents[idx];
        if (e->state == 0) break;
        if (e->state == 2) { if (tomb_idx < 0) tomb_idx = (int)idx; }
        else if (val_eq(e->key, key)) {
            vm_write_value(vm, &e->val, val);
            return true;
        }
        idx = (idx + 1) % (u32)m->cap;
    } while (idx != start);

    int target = tomb_idx >= 0 ? tomb_idx : (int)idx;
    MapEnt *e = &m->ents[target];
    bool was_tomb = e->state == 2;
    if (was_tomb) m->tombs--;
    e->state = 1;
    e->hash = h;
    e->key = key;
    vm_write_value(vm, &e->val, val);
    if (!was_tomb) m->len++;
    if (m->order_len >= m->order_cap) {
        m->order_cap = m->order_cap ? m->order_cap * 2 : 8;
        m->order = xrealloc(m->order, sizeof(int) * (size_t)m->order_cap);
    }
    m->order[m->order_len++] = target;
    return true;
}

bool vm_map_get(ObjMap *m, Value key, Value *out) {
    if (m->len == 0) return false;
    if (key.kind == VAL_FLOAT) return false;
    u32 h = val_hash(key);
    u32 idx = h % (u32)m->cap;
    u32 start = idx;
    do {
        MapEnt *e = &m->ents[idx];
        if (e->state == 0) return false;
        if (e->state == 1 && val_eq(e->key, key)) { *out = e->val; return true; }
        idx = (idx + 1) % (u32)m->cap;
    } while (idx != start);
    return false;
}

bool vm_map_remove(ObjMap *m, Value key) {
    if (key.kind == VAL_FLOAT) return false;
    u32 h = val_hash(key);
    u32 idx = h % (u32)m->cap;
    u32 start = idx;
    do {
        MapEnt *e = &m->ents[idx];
        if (e->state == 0) return false;
        if (e->state == 1 && val_eq(e->key, key)) {
            e->state = 2;
            m->len--;
            m->tombs++;
            return true;
        }
        idx = (idx + 1) % (u32)m->cap;
    } while (idx != start);
    return false;
}

/* ------------------------------------------------------------------ */
/* Environments.                                                       */
/* ------------------------------------------------------------------ */
void env_init(Env *e) { e->ents = NULL; e->cap = 0; e->len = 0; }

void env_free(Env *e) {
    for (int i = 0; i < e->cap; i++)
        if (e->ents && e->ents[i].used) free(e->ents[i].key);
    free(e->ents);
    e->ents = NULL;
    e->cap = e->len = 0;
}

static void env_grow(Env *e) {
    int ncap = e->cap ? e->cap * 2 : 16;
    struct EnvEnt *old = e->ents;
    int ocap = e->cap;
    e->ents = xmalloc(sizeof(struct EnvEnt) * (size_t)ncap);
    memset(e->ents, 0, sizeof(struct EnvEnt) * (size_t)ncap);
    e->cap = ncap;
    e->len = 0;
    for (int i = 0; i < ocap; i++) {
        if (!old || !old[i].used) continue;
        u32 h = 5381;
        for (const char *p = old[i].key; *p; p++) h = h * 33 + (u8)*p;
        u32 idx = h % (u32)ncap;
        while (e->ents[idx].used) idx = (idx + 1) % (u32)ncap;
        e->ents[idx] = old[i];
        e->len++;
    }
    free(old);
}

bool env_get(Env *e, const char *key, Value *out) {
    if (e->cap == 0) return false;
    u32 h = 5381;
    for (const char *p = key; *p; p++) h = h * 33 + (u8)*p;
    u32 idx = h % (u32)e->cap;
    u32 start = idx;
    do {
        struct EnvEnt *ent = &e->ents[idx];
        if (!ent->used) return false;
        if (strcmp(ent->key, key) == 0) { *out = ent->val; return true; }
        idx = (idx + 1) % (u32)e->cap;
    } while (idx != start);
    return false;
}

void env_set(Env *e, const char *key, Value v) {
    if (e->len + 1 > e->cap * 3 / 4) env_grow(e);
    u32 h = 5381;
    for (const char *p = key; *p; p++) h = h * 33 + (u8)*p;
    u32 idx = h % (u32)e->cap;
    u32 start = idx;
    do {
        struct EnvEnt *ent = &e->ents[idx];
        if (!ent->used) {
            ent->used = true;
            ent->key = xstrdup(key);
            ent->val = v;
            e->len++;
            return;
        }
        if (strcmp(ent->key, key) == 0) { ent->val = v; return; }
        idx = (idx + 1) % (u32)e->cap;
    } while (idx != start);
}

/* ------------------------------------------------------------------ */
/* Garbage collector: mark & sweep.                                    */
/* ------------------------------------------------------------------ */
static void mark_value(VM *vm, Value v);

static void mark_obj(VM *vm, Obj *o) {
    if (!o || o->marked) return;
    o->marked = true;
    switch (o->kind) {
    case OBJ_STRING: case OBJ_RANGE: case OBJ_NATIVE: break;
    case OBJ_ARRAY: {
        ObjArray *a = (ObjArray *)o;
        for (int i = 0; i < a->len; i++) mark_value(vm, a->items[i]);
        break;
    }
    case OBJ_MAP: {
        ObjMap *m = (ObjMap *)o;
        for (int i = 0; i < m->cap; i++)
            if (m->ents[i].state == 1) {
                mark_value(vm, m->ents[i].key);
                mark_value(vm, m->ents[i].val);
            }
        break;
    }
    case OBJ_ITER: mark_value(vm, ((ObjIter *)o)->coll); break;
    case OBJ_UPVAL: {
        ObjUpval *u = (ObjUpval *)o;
        if (u->loc) mark_value(vm, *u->loc);
        else mark_value(vm, u->closed);
        break;
    }
    case OBJ_FN: {
        ObjFn *f = (ObjFn *)o;
        for (int i = 0; i < f->fn->nupvals; i++)
            if (f->up && f->up[i]) mark_obj(vm, (Obj *)f->up[i]);
        if (f->mod) mark_obj(vm, (Obj *)f->mod);
        break;
    }
    case OBJ_BOUND: {
        ObjBound *b = (ObjBound *)o;
        mark_value(vm, b->recv);
        mark_obj(vm, b->method);
        break;
    }
    case OBJ_CLASS: {
        ObjClass *c = (ObjClass *)o;
        if (c->super) mark_obj(vm, (Obj *)c->super);
        for (int i = 0; i < c->method_count; i++)
            if (c->methods[i]) mark_obj(vm, (Obj *)c->methods[i]);
        break;
    }
    case OBJ_INSTANCE: {
        ObjInstance *inst = (ObjInstance *)o;
        mark_obj(vm, (Obj *)inst->cls);
        for (int i = 0; i < inst->cls->field_count; i++) mark_value(vm, inst->fields[i]);
        break;
    }
    case OBJ_MODULE: {
        ObjModule *m = (ObjModule *)o;
        for (int i = 0; i < m->globals.cap; i++)
            if (m->globals.ents && m->globals.ents[i].used)
                mark_value(vm, m->globals.ents[i].val);
        break;
    }
    case OBJ_FUTURE: {
        ObjFuture *f = (ObjFuture *)o;
        mark_value(vm, f->result);
        break;
    }
    }
}

static void mark_value(VM *vm, Value v) {
    if (v.kind == VAL_OBJ) mark_obj(vm, v.as.o);
}

static void mark_frame(VM *vm, Frame *f) {
    for (Frame *fr = f; fr; fr = fr->caller) {
        if (fr->slots)
            for (int i = 0; i < fr->fn->nslots; i++)
                mark_value(vm, fr->slots[i]);
        if (fr->upvals)
            for (int i = 0; i < fr->fn->nupvals; i++)
                if (fr->upvals[i]) mark_obj(vm, (Obj *)fr->upvals[i]);
        if (fr->pending_kind == 1) mark_value(vm, fr->pending_val);
    }
}

void vm_gc_collect(VM *vm) {
    vm->gc_cycles++;
    /* mark roots */
    for (int i = 0; i < vm->root_count; i++) mark_value(vm, *vm->roots[i]);
    for (Task *t = vm->all_tasks; t; t = t->allnext) {
        if (t->frame) mark_frame(vm, t->frame);
        for (ObjUpval *u = t->open_upvals; u; u = u->open_next)
            mark_obj(vm, (Obj *)u);
        if (t->waiting_on) mark_obj(vm, (Obj *)t->waiting_on);
        if (t->has_result) mark_value(vm, t->result);
        if (t->has_error) mark_value(vm, t->error);
    }
    for (int i = 0; i < vm->timer_count; i++) mark_obj(vm, (Obj *)vm->timers[i].fut);
    for (int i = 0; i < vm->module_count; i++) mark_obj(vm, (Obj *)vm->modules[i]);
    if (vm->has_uncaught) mark_value(vm, vm->thrown);

    /* sweep */
    Obj **p = &vm->objects;
    size_t freed_bytes = 0;
    while (*p) {
        Obj *o = *p;
        if (!o->marked) {
            *p = o->next;
            switch (o->kind) {
            case OBJ_STRING:
                freed_bytes += sizeof(ObjString) + (size_t)((ObjString *)o)->len + 1;
                free(((ObjString *)o)->chars);
                break;
            case OBJ_ARRAY:
                freed_bytes += sizeof(ObjArray) + sizeof(Value) * (size_t)((ObjArray *)o)->cap;
                free(((ObjArray *)o)->items);
                break;
            case OBJ_MAP:
                freed_bytes += sizeof(ObjMap) + sizeof(MapEnt) * (size_t)((ObjMap *)o)->cap;
                free(((ObjMap *)o)->ents);
                free(((ObjMap *)o)->order);
                break;
            case OBJ_FN:
                freed_bytes += sizeof(ObjFn);
                free(((ObjFn *)o)->up);
                break;
            case OBJ_INSTANCE:
                freed_bytes += sizeof(ObjInstance);
                free(((ObjInstance *)o)->fields);
                break;
            case OBJ_MODULE:
                freed_bytes += sizeof(ObjModule);
                env_free(&((ObjModule *)o)->globals);
                break;
            case OBJ_FUTURE:
                freed_bytes += sizeof(ObjFuture);
                free(((ObjFuture *)o)->waiters);
                break;
            default:
                freed_bytes += sizeof(Obj) + 64;
                break;
            }
            free(o);
        } else {
            o->marked = false;
            p = &o->next;
        }
    }
    vm->bytes_allocated = vm->bytes_allocated > freed_bytes ? vm->bytes_allocated - freed_bytes : 0;
    vm->gc_threshold = vm->bytes_allocated * 2 + (1u << 20);
}

void vm_push_root(VM *vm, Value *v) {
    if (vm->root_count >= vm->root_cap) {
        vm->root_cap = vm->root_cap ? vm->root_cap * 2 : 16;
        vm->roots = xrealloc(vm->roots, sizeof(Value *) * (size_t)vm->root_cap);
    }
    vm->roots[vm->root_count++] = v;
}
void vm_pop_root(VM *vm) { if (vm->root_count > 0) vm->root_count--; }

/* ------------------------------------------------------------------ */
/* Struct value-copy semantics.                                        */
/* ------------------------------------------------------------------ */
void vm_write_value(VM *vm, Value *dst, Value src) {
    if (src.kind == VAL_OBJ && src.as.o->kind == OBJ_INSTANCE) {
        ObjInstance *inst = (ObjInstance *)src.as.o;
        if (inst->cls->is_struct) {
            ObjInstance *copy = vm_new_instance(vm, inst->cls);
            for (int i = 0; i < inst->cls->field_count; i++)
                vm_write_value(vm, &copy->fields[i], inst->fields[i]);
            *dst = val_obj((Obj *)copy);
            return;
        }
    }
    *dst = src;
}

void vm_free_objects(VM *vm) {
    Obj *o = vm->objects;
    while (o) {
        Obj *next = o->next;
        switch (o->kind) {
        case OBJ_STRING: free(((ObjString *)o)->chars); break;
        case OBJ_ARRAY: free(((ObjArray *)o)->items); break;
        case OBJ_MAP:
            free(((ObjMap *)o)->ents);
            free(((ObjMap *)o)->order);
            break;
        case OBJ_FN: free(((ObjFn *)o)->up); break;
        case OBJ_INSTANCE: free(((ObjInstance *)o)->fields); break;
        case OBJ_MODULE: env_free(&((ObjModule *)o)->globals); break;
        case OBJ_FUTURE: free(((ObjFuture *)o)->waiters); break;
        default: break;
        }
        free(o);
        o = next;
    }
    vm->objects = NULL;
    vm->bytes_allocated = 0;
}
