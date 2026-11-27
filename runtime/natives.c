/*
 * Farx - Native functions and builtin methods.
 *
 * Implements the free builtins (print, str, int, float, len, ...),
 * builtin methods on Array/String/Map/Range and the native stdlib
 * modules: fs, sys, time, json and math.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#define _POSIX_C_SOURCE 200809L
#include "vm.h"
#include <dirent.h>
#include <math.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <ctype.h>

/* cross-module hooks */
Value vm_arith_cmp(VM *vm, TokenKind op, Value a, Value b, int line);
double vm_wall_ms(void);
double vm_mono_ms(void);
void vm_add_timer(VM *vm, double at, ObjFuture *f);
void vm_destroy_module_shallow(ObjModule *m);
static Value arith_lt(VM *vm, Value a, Value b);

/* ------------------------------------------------------------------ */
/* Free builtins.                                                      */
/* ------------------------------------------------------------------ */
static Value nat_print(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    StrBuf sb; sb_init(&sb);
    for (int i = 0; i < argc; i++) {
        if (i) sb_append(&sb, " ");
        char *s = val_to_string(vm, args[i]);
        sb_append(&sb, s);
        free(s);
    }
    sb_putc(&sb, '\n');
    vm_write(vm, sb.data ? sb.data : "\n", sb.len);
    sb_free(&sb);
    return val_nil();
}

static Value nat_str(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 1) return val_obj((Obj *)vm_new_string_from(vm, "nil"));
    char *s = val_to_string(vm, args[0]);
    Value r = val_obj((Obj *)vm_new_string_from(vm, s));
    free(s);
    return r;
}

static Value nat_int(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 1) return val_int(0);
    Value v = args[0];
    if (v.kind == VAL_INT) return v;
    if (v.kind == VAL_FLOAT) return val_int((i64)v.as.f);
    if (v.kind == VAL_BOOL) return val_int(v.as.b ? 1 : 0);
    if (v.kind == VAL_OBJ && v.as.o->kind == OBJ_STRING)
        return val_int(strtoll(((ObjString *)v.as.o)->chars, NULL, 10));
    return val_int(0);
}

static Value nat_float(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 1) return val_float(0);
    Value v = args[0];
    if (v.kind == VAL_FLOAT) return v;
    if (v.kind == VAL_INT) return val_float((f64)v.as.i);
    if (v.kind == VAL_OBJ && v.as.o->kind == OBJ_STRING)
        return val_float(strtod(((ObjString *)v.as.o)->chars, NULL));
    return val_float(0);
}

static Value nat_len(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)vm;
    if (argc < 1 || args[0].kind != VAL_OBJ) return val_int(0);
    Obj *o = args[0].as.o;
    if (o->kind == OBJ_ARRAY) return val_int(((ObjArray *)o)->len);
    if (o->kind == OBJ_STRING) return val_int(((ObjString *)o)->len);
    if (o->kind == OBJ_MAP) return val_int(((ObjMap *)o)->len);
    if (o->kind == OBJ_RANGE) {
        ObjRange *r = (ObjRange *)o;
        i64 n = r->inc ? (r->hi - r->lo + 1) : (r->hi - r->lo);
        return val_int(n > 0 ? n : 0);
    }
    return val_int(0);
}

static Value nat_type_of(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)vm;
    if (argc < 1) return val_obj((Obj *)vm_new_string_from(vm, "Nil"));
    Value v = args[0];
    const char *t;
    switch (v.kind) {
    case VAL_NIL: t = "Nil"; break;
    case VAL_BOOL: t = "Bool"; break;
    case VAL_INT: t = "Int"; break;
    case VAL_FLOAT: t = "Float"; break;
    case VAL_OBJ:
        switch (v.as.o->kind) {
        case OBJ_STRING: t = "String"; break;
        case OBJ_ARRAY: t = "Array"; break;
        case OBJ_MAP: t = "Map"; break;
        case OBJ_RANGE: t = "Range"; break;
        case OBJ_FN: case OBJ_NATIVE: case OBJ_BOUND: t = "Fn"; break;
        case OBJ_CLASS: t = "Class"; break;
        case OBJ_INSTANCE: {
            ObjInstance *inst = (ObjInstance *)v.as.o;
            return val_obj((Obj *)vm_new_string_from(vm, inst->cls->name));
        }
        case OBJ_MODULE: t = "Module"; break;
        case OBJ_FUTURE: t = "Future"; break;
        default: t = "Object"; break;
        }
        break;
    default: t = "Nil"; break;
    }
    return val_obj((Obj *)vm_new_string_from(vm, t));
}

static Value nat_assert(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 1 || !val_truthy(args[0])) {
        StrBuf sb; sb_init(&sb);
        sb_append(&sb, "assertion failed");
        if (argc >= 2) {
            char *s = val_to_string(vm, args[1]);
            sb_printf(&sb, ": %s", s);
            free(s);
        }
        vm->native_thrown = val_obj((Obj *)vm_new_string_from(vm, sb.data));
        vm->native_throw_flag = true;
        sb_free(&sb);
    }
    return val_nil();
}

static Value nat_panic(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    StrBuf sb; sb_init(&sb);
    sb_append(&sb, "panic");
    if (argc >= 1) {
        char *s = val_to_string(vm, args[0]);
        sb_printf(&sb, ": %s", s);
        free(s);
    }
    vm->native_thrown = val_obj((Obj *)vm_new_string_from(vm, sb.data));
    vm->native_throw_flag = true;
    sb_free(&sb);
    return val_nil();
}

static Value nat_spawn(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 1) return val_nil();
    return vm_spawn_fn(vm, args[0], argc > 1 ? args + 1 : NULL, argc - 1);
}

void natives_install_builtins(VM *vm, ObjModule *mod) {
    env_set(&mod->globals, "print", val_obj((Obj *)vm_new_native(vm, "print", nat_print, 0, true)));
    env_set(&mod->globals, "str", val_obj((Obj *)vm_new_native(vm, "str", nat_str, 1, false)));
    env_set(&mod->globals, "int", val_obj((Obj *)vm_new_native(vm, "int", nat_int, 1, false)));
    env_set(&mod->globals, "float", val_obj((Obj *)vm_new_native(vm, "float", nat_float, 1, false)));
    env_set(&mod->globals, "len", val_obj((Obj *)vm_new_native(vm, "len", nat_len, 1, false)));
    env_set(&mod->globals, "type_of", val_obj((Obj *)vm_new_native(vm, "type_of", nat_type_of, 1, false)));
    env_set(&mod->globals, "assert", val_obj((Obj *)vm_new_native(vm, "assert", nat_assert, 1, true)));
    env_set(&mod->globals, "panic", val_obj((Obj *)vm_new_native(vm, "panic", nat_panic, 1, true)));
    env_set(&mod->globals, "spawn", val_obj((Obj *)vm_new_native(vm, "spawn", nat_spawn, 1, true)));
}

/* ------------------------------------------------------------------ */
/* Builtin method core helpers.                                        */
/* ------------------------------------------------------------------ */
static Value str_upper(VM *vm, ObjString *s, bool up) {
    char *buf = xmalloc((size_t)s->len + 1);
    for (int i = 0; i < s->len; i++) {
        char c = s->chars[i];
        buf[i] = up ? (c >= 'a' && c <= 'z' ? c - 32 : c)
                    : (c >= 'A' && c <= 'Z' ? c + 32 : c);
    }
    buf[s->len] = 0;
    Value r = val_obj((Obj *)vm_new_string(vm, buf, s->len));
    free(buf);
    return r;
}

static Value str_trim(VM *vm, ObjString *s) {
    int start = 0, end = s->len - 1;
    while (start < s->len && (s->chars[start] == ' ' || s->chars[start] == '\t' ||
                              s->chars[start] == '\n' || s->chars[start] == '\r')) start++;
    while (end >= start && (s->chars[end] == ' ' || s->chars[end] == '\t' ||
                            s->chars[end] == '\n' || s->chars[end] == '\r')) end--;
    int len = end - start + 1;
    if (len <= 0) return val_obj((Obj *)vm_new_string_from(vm, ""));
    return val_obj((Obj *)vm_new_string(vm, s->chars + start, len));
}

static Value str_split(VM *vm, ObjString *s, ObjString *sep) {
    ObjArray *arr = vm_new_array(vm, 4);
    if (sep->len == 0) {
        for (int i = 0; i < s->len; i++)
            vm_array_push(vm, arr, val_obj((Obj *)vm_new_string(vm, s->chars + i, 1)));
        return val_obj((Obj *)arr);
    }
    int start = 0;
    for (int i = 0; i + sep->len <= s->len;) {
        if (memcmp(s->chars + i, sep->chars, (size_t)sep->len) == 0) {
            vm_array_push(vm, arr, val_obj((Obj *)vm_new_string(vm, s->chars + start, i - start)));
            i += sep->len;
            start = i;
        } else i++;
    }
    vm_array_push(vm, arr, val_obj((Obj *)vm_new_string(vm, s->chars + start, s->len - start)));
    return val_obj((Obj *)arr);
}

static Value str_replace(VM *vm, ObjString *s, ObjString *from, ObjString *to) {
    StrBuf sb; sb_init(&sb);
    if (from->len == 0) {
        sb_append_n(&sb, s->chars, (size_t)s->len);
        Value r = val_obj((Obj *)vm_new_string(vm, sb.data ? sb.data : "", (int)sb.len));
        sb_free(&sb);
        return r;
    }
    int i = 0;
    while (i < s->len) {
        if (i + from->len <= s->len && memcmp(s->chars + i, from->chars, (size_t)from->len) == 0) {
            sb_append_n(&sb, to->chars, (size_t)to->len);
            i += from->len;
        } else {
            sb_putc(&sb, s->chars[i]);
            i++;
        }
    }
    Value r = val_obj((Obj *)vm_new_string(vm, sb.data ? sb.data : "", (int)sb.len));
    sb_free(&sb);
    return r;
}

static int str_find(ObjString *s, ObjString *needle, int from) {
    if (needle->len == 0) return from;
    for (int i = from; i + needle->len <= s->len; i++)
        if (memcmp(s->chars + i, needle->chars, (size_t)needle->len) == 0) return i;
    return -1;
}

static bool builtin_method_exists(Value obj, const char *name) {
    if (obj.kind != VAL_OBJ) return false;
    Obj *o = obj.as.o;
    static const char *ARRAY_METHODS[] = {"len", "is_empty", "push", "pop", "insert",
        "remove_at", "index_of", "contains", "join", "slice", "reverse", "sort",
        "clear", "first", "last", "clone", NULL};
    static const char *STRING_METHODS[] = {"len", "is_empty", "upper", "lower", "trim",
        "split", "contains", "starts_with", "ends_with", "replace", "substring",
        "index_of", "char_at", "to_int", "to_float", "repeat", "chars", NULL};
    static const char *MAP_METHODS[] = {"len", "is_empty", "keys", "values", "contains",
        "get", "get_or", "remove", "clear", "merge", NULL};
    static const char *RANGE_METHODS[] = {"contains", "to_array", NULL};
    const char **table = NULL;
    if (o->kind == OBJ_ARRAY) table = ARRAY_METHODS;
    else if (o->kind == OBJ_STRING) table = STRING_METHODS;
    else if (o->kind == OBJ_MAP) table = MAP_METHODS;
    else if (o->kind == OBJ_RANGE) table = RANGE_METHODS;
    if (!table) return false;
    for (int i = 0; table[i]; i++)
        if (strcmp(table[i], name) == 0) return true;
    return false;
}

bool natives_is_builtin_method(Value obj, const char *name) {
    return builtin_method_exists(obj, name);
}

static bool method(VM *vm, Value obj, const char *name, Value *args, int argc, Value *out) {
    (void)vm;
    if (obj.kind != VAL_OBJ) return false;
    Obj *o = obj.as.o;

    if (o->kind == OBJ_ARRAY) {
        ObjArray *a = (ObjArray *)o;
        if (strcmp(name, "len") == 0) { *out = val_int(a->len); return true; }
        if (strcmp(name, "is_empty") == 0) { *out = val_bool(a->len == 0); return true; }
        if (strcmp(name, "push") == 0) {
            for (int i = 0; i < argc; i++) vm_array_push(vm, a, args[i]);
            *out = val_nil(); return true;
        }
        if (strcmp(name, "pop") == 0) {
            if (a->len == 0) { vm_runtime_error(vm, 0, "pop from empty array"); return false; }
            *out = a->items[--a->len];
            return true;
        }
        if (strcmp(name, "insert") == 0) {
            if (argc < 2 || args[0].kind != VAL_INT) { vm_runtime_error(vm, 0, "insert(index, value)"); return false; }
            i64 idx = args[0].as.i;
            if (idx < 0 || idx > a->len) { vm_runtime_error(vm, 0, "insert index out of bounds"); return false; }
            vm_array_push(vm, a, val_nil());
            for (i64 i = a->len - 1; i > idx; i--) a->items[i] = a->items[i - 1];
            a->items[idx] = args[1];
            *out = val_nil(); return true;
        }
        if (strcmp(name, "remove_at") == 0) {
            if (argc < 1 || args[0].kind != VAL_INT || args[0].as.i < 0 || args[0].as.i >= a->len) {
                vm_runtime_error(vm, 0, "remove_at index out of bounds"); return false;
            }
            i64 idx = args[0].as.i;
            Value v = a->items[idx];
            for (i64 i = idx; i < a->len - 1; i++) a->items[i] = a->items[i + 1];
            a->len--;
            *out = v; return true;
        }
        if (strcmp(name, "index_of") == 0) {
            for (int i = 0; i < a->len; i++)
                if (val_eq(a->items[i], argc > 0 ? args[0] : val_nil())) { *out = val_int(i); return true; }
            *out = val_int(-1); return true;
        }
        if (strcmp(name, "contains") == 0) {
            for (int i = 0; i < a->len; i++)
                if (val_eq(a->items[i], argc > 0 ? args[0] : val_nil())) { *out = val_bool(true); return true; }
            *out = val_bool(false); return true;
        }
        if (strcmp(name, "join") == 0) {
            StrBuf sb; sb_init(&sb);
            ObjString *sep = argc > 0 && args[0].kind == VAL_OBJ && args[0].as.o->kind == OBJ_STRING
                                 ? (ObjString *)args[0].as.o : NULL;
            for (int i = 0; i < a->len; i++) {
                if (i && sep) sb_append_n(&sb, sep->chars, (size_t)sep->len);
                char *s = val_to_string(vm, a->items[i]);
                sb_append(&sb, s);
                free(s);
            }
            *out = val_obj((Obj *)vm_new_string(vm, sb.data ? sb.data : "", (int)sb.len));
            sb_free(&sb);
            return true;
        }
        if (strcmp(name, "slice") == 0) {
            i64 lo = argc > 0 && args[0].kind == VAL_INT ? args[0].as.i : 0;
            i64 hi = argc > 1 && args[1].kind == VAL_INT ? args[1].as.i : a->len;
            if (lo < 0) lo = 0;
            if (hi > a->len) hi = a->len;
            ObjArray *r = vm_new_array(vm, (int)(hi > lo ? hi - lo : 0));
            for (i64 i = lo; i < hi; i++) vm_array_push(vm, r, a->items[i]);
            *out = val_obj((Obj *)r); return true;
        }
        if (strcmp(name, "reverse") == 0) {
            ObjArray *r = vm_new_array(vm, a->len);
            for (int i = a->len - 1; i >= 0; i--) vm_array_push(vm, r, a->items[i]);
            *out = val_obj((Obj *)r); return true;
        }
        if (strcmp(name, "sort") == 0) {
            /* insertion sort for correctness; fast enough for moderate sizes */
            for (int i = 1; i < a->len; i++) {
                Value key = a->items[i];
                int j = i - 1;
                while (j >= 0) {
                    Value cmp = arith_lt(vm, a->items[j], key);
                    if (cmp.kind == VAL_BOOL && cmp.as.b) break;
                    a->items[j + 1] = a->items[j];
                    j--;
                }
                a->items[j + 1] = key;
            }
            *out = val_nil(); return true;
        }
        if (strcmp(name, "clear") == 0) { a->len = 0; *out = val_nil(); return true; }
        if (strcmp(name, "first") == 0) {
            if (a->len == 0) { vm_runtime_error(vm, 0, "first of empty array"); return false; }
            *out = a->items[0]; return true;
        }
        if (strcmp(name, "last") == 0) {
            if (a->len == 0) { vm_runtime_error(vm, 0, "last of empty array"); return false; }
            *out = a->items[a->len - 1]; return true;
        }
        if (strcmp(name, "clone") == 0) {
            ObjArray *r = vm_new_array(vm, a->len);
            for (int i = 0; i < a->len; i++) vm_array_push(vm, r, a->items[i]);
            *out = val_obj((Obj *)r); return true;
        }
        return false;
    }

    if (o->kind == OBJ_STRING) {
        ObjString *s = (ObjString *)o;
        if (strcmp(name, "len") == 0) { *out = val_int(s->len); return true; }
        if (strcmp(name, "is_empty") == 0) { *out = val_bool(s->len == 0); return true; }
        if (strcmp(name, "upper") == 0) { *out = str_upper(vm, s, true); return true; }
        if (strcmp(name, "lower") == 0) { *out = str_upper(vm, s, false); return true; }
        if (strcmp(name, "trim") == 0) { *out = str_trim(vm, s); return true; }
        if (strcmp(name, "split") == 0) {
            if (argc < 1 || args[0].kind != VAL_OBJ || args[0].as.o->kind != OBJ_STRING) {
                vm_runtime_error(vm, 0, "split expects a String separator"); return false;
            }
            *out = str_split(vm, s, (ObjString *)args[0].as.o); return true;
        }
        if (strcmp(name, "contains") == 0) {
            if (argc < 1) return false;
            *out = val_bool(str_find(s, (ObjString *)args[0].as.o, 0) >= 0); return true;
        }
        if (strcmp(name, "starts_with") == 0) {
            if (argc < 1) return false;
            ObjString *p = (ObjString *)args[0].as.o;
            *out = val_bool(s->len >= p->len && memcmp(s->chars, p->chars, (size_t)p->len) == 0);
            return true;
        }
        if (strcmp(name, "ends_with") == 0) {
            if (argc < 1) return false;
            ObjString *p = (ObjString *)args[0].as.o;
            *out = val_bool(s->len >= p->len && memcmp(s->chars + s->len - p->len, p->chars, (size_t)p->len) == 0);
            return true;
        }
        if (strcmp(name, "replace") == 0) {
            if (argc < 2) return false;
            *out = str_replace(vm, s, (ObjString *)args[0].as.o, (ObjString *)args[1].as.o);
            return true;
        }
        if (strcmp(name, "substring") == 0) {
            i64 lo = argc > 0 && args[0].kind == VAL_INT ? args[0].as.i : 0;
            i64 hi = argc > 1 && args[1].kind == VAL_INT ? args[1].as.i : s->len;
            if (lo < 0) lo = 0;
            if (hi > s->len) hi = s->len;
            *out = hi > lo ? val_obj((Obj *)vm_new_string(vm, s->chars + lo, (int)(hi - lo)))
                           : val_obj((Obj *)vm_new_string_from(vm, ""));
            return true;
        }
        if (strcmp(name, "index_of") == 0) {
            if (argc < 1) return false;
            *out = val_int(str_find(s, (ObjString *)args[0].as.o, 0)); return true;
        }
        if (strcmp(name, "char_at") == 0) {
            if (argc < 1 || args[0].kind != VAL_INT || args[0].as.i < 0 || args[0].as.i >= s->len) {
                vm_runtime_error(vm, 0, "char_at index out of bounds"); return false;
            }
            *out = val_obj((Obj *)vm_new_string(vm, s->chars + args[0].as.i, 1)); return true;
        }
        if (strcmp(name, "to_int") == 0) {
            char *end;
            i64 r = strtoll(s->chars, &end, 10);
            if (end == s->chars) { vm_runtime_error(vm, 0, "cannot parse \"%s\" as Int", s->chars); return false; }
            *out = val_int(r); return true;
        }
        if (strcmp(name, "to_float") == 0) {
            *out = val_float(strtod(s->chars, NULL)); return true;
        }
        if (strcmp(name, "repeat") == 0) {
            i64 n = argc > 0 && args[0].kind == VAL_INT ? args[0].as.i : 0;
            if (n < 0) n = 0;
            if ((i64)s->len * n > (1 << 22)) { vm_runtime_error(vm, 0, "repeat result too large"); return false; }
            StrBuf sb; sb_init(&sb);
            for (i64 i = 0; i < n; i++) sb_append_n(&sb, s->chars, (size_t)s->len);
            *out = val_obj((Obj *)vm_new_string(vm, sb.data ? sb.data : "", (int)sb.len));
            sb_free(&sb);
            return true;
        }
        if (strcmp(name, "chars") == 0) {
            ObjArray *arr = vm_new_array(vm, s->len);
            int i = 0;
            while (i < s->len) {
                int ch = 1;
                u8 c = (u8)s->chars[i];
                if (c >= 0xF0) ch = 4; else if (c >= 0xE0) ch = 3; else if (c >= 0xC0) ch = 2;
                if (i + ch > s->len) ch = 1;
                vm_array_push(vm, arr, val_obj((Obj *)vm_new_string(vm, s->chars + i, ch)));
                i += ch;
            }
            *out = val_obj((Obj *)arr); return true;
        }
        return false;
    }

    if (o->kind == OBJ_MAP) {
        ObjMap *m = (ObjMap *)o;
        if (strcmp(name, "len") == 0) { *out = val_int(m->len); return true; }
        if (strcmp(name, "is_empty") == 0) { *out = val_bool(m->len == 0); return true; }
        if (strcmp(name, "keys") == 0) {
            ObjArray *arr = vm_new_array(vm, m->len);
            for (int i = 0; i < m->order_len; i++) {
                MapEnt *e = &m->ents[m->order[i]];
                if (e->state == 1) vm_array_push(vm, arr, e->key);
            }
            *out = val_obj((Obj *)arr); return true;
        }
        if (strcmp(name, "values") == 0) {
            ObjArray *arr = vm_new_array(vm, m->len);
            for (int i = 0; i < m->order_len; i++) {
                MapEnt *e = &m->ents[m->order[i]];
                if (e->state == 1) vm_array_push(vm, arr, e->val);
            }
            *out = val_obj((Obj *)arr); return true;
        }
        if (strcmp(name, "contains") == 0) {
            Value v;
            *out = val_bool(argc > 0 && vm_map_get(m, args[0], &v)); return true;
        }
        if (strcmp(name, "get") == 0) {
            Value v;
            if (argc < 1 || !vm_map_get(m, args[0], &v)) {
                vm_runtime_error(vm, 0, "key not found");
                return false;
            }
            *out = v; return true;
        }
        if (strcmp(name, "get_or") == 0) {
            Value v;
            if (argc >= 2 && vm_map_get(m, args[0], &v)) *out = v;
            else *out = argc >= 2 ? args[1] : val_nil();
            return true;
        }
        if (strcmp(name, "remove") == 0) {
            *out = val_bool(argc > 0 && vm_map_remove(m, args[0])); return true;
        }
        if (strcmp(name, "clear") == 0) {
            memset(m->ents, 0, sizeof(MapEnt) * (size_t)m->cap);
            m->len = 0; m->tombs = 0; m->order_len = 0;
            *out = val_nil(); return true;
        }
        if (strcmp(name, "merge") == 0) {
            if (argc < 1 || args[0].kind != VAL_OBJ || args[0].as.o->kind != OBJ_MAP) return false;
            ObjMap *other = (ObjMap *)args[0].as.o;
            for (int i = 0; i < other->order_len; i++) {
                MapEnt *e = &other->ents[other->order[i]];
                if (e->state == 1) vm_map_set(vm, m, e->key, e->val);
            }
            *out = val_obj((Obj *)m); return true;
        }
        return false;
    }

    if (o->kind == OBJ_RANGE) {
        ObjRange *r = (ObjRange *)o;
        if (strcmp(name, "contains") == 0) {
            bool c = argc > 0 && args[0].kind == VAL_INT &&
                     args[0].as.i >= r->lo &&
                     (r->inc ? args[0].as.i <= r->hi : args[0].as.i < r->hi);
            *out = val_bool(c); return true;
        }
        if (strcmp(name, "to_array") == 0) {
            ObjArray *arr = vm_new_array(vm, 16);
            for (i64 i = r->lo; r->inc ? i <= r->hi : i < r->hi; i++)
                vm_array_push(vm, arr, val_int(i));
            *out = val_obj((Obj *)arr); return true;
        }
        return false;
    }
    return false;
}

static Value arith_lt(VM *vm, Value a, Value b) {
    return vm_arith_cmp(vm, TK_LT, a, b, 0);
}

bool natives_call_method(VM *vm, Value obj, const char *name,
                         Value *args, int argc, Value *out) {
    return method(vm, obj, name, args, argc, out);
}

/* bound-method dispatch: self->ctx carries the method name */
Value natives_bound_dispatch(VM *vm, ObjNative *self, Value *args, int argc) {
    const char *name = (const char *)self->ctx;
    Value out = val_nil();
    if (argc < 1) {
        vm_runtime_error(vm, 0, "internal: bound dispatch without receiver");
        return val_nil();
    }
    if (!method(vm, args[0], name, args + 1, argc - 1, &out)) {
        if (!vm->native_throw_flag)
            vm_runtime_error(vm, 0, "no method '%s' on this value", name);
    }
    return out;
}

/* ------------------------------------------------------------------ */
/* Native module: fs                                                   */
/* ------------------------------------------------------------------ */
static Value fs_read(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 1 || args[0].kind != VAL_OBJ || args[0].as.o->kind != OBJ_STRING) {
        vm_runtime_error(vm, 0, "fs.read_file(path: String)");
        return val_nil();
    }
    const char *path = ((ObjString *)args[0].as.o)->chars;
    size_t len;
    char *data = read_file_or_null(path, &len);
    if (!data) {
        vm_runtime_error(vm, 0, "cannot read file '%s'", path);
        return val_nil();
    }
    Value r = val_obj((Obj *)vm_new_string(vm, data, (int)len));
    free(data);
    return r;
}

static Value fs_write(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 2 || args[0].kind != VAL_OBJ || args[0].as.o->kind != OBJ_STRING ||
        args[1].kind != VAL_OBJ || args[1].as.o->kind != OBJ_STRING) {
        vm_runtime_error(vm, 0, "fs.write_file(path: String, content: String)");
        return val_nil();
    }
    const char *path = ((ObjString *)args[0].as.o)->chars;
    ObjString *content = (ObjString *)args[1].as.o;
    if (!write_file_atomic(path, content->chars, (size_t)content->len)) {
        vm_runtime_error(vm, 0, "cannot write file '%s'", path);
    }
    return val_nil();
}

static Value fs_append(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 2 || args[0].kind != VAL_OBJ || args[0].as.o->kind != OBJ_STRING ||
        args[1].kind != VAL_OBJ || args[1].as.o->kind != OBJ_STRING) {
        vm_runtime_error(vm, 0, "fs.append_file(path: String, content: String)");
        return val_nil();
    }
    const char *path = ((ObjString *)args[0].as.o)->chars;
    ObjString *content = (ObjString *)args[1].as.o;
    FILE *f = fopen(path, "ab");
    if (!f) { vm_runtime_error(vm, 0, "cannot open file '%s'", path); return val_nil(); }
    fwrite(content->chars, 1, (size_t)content->len, f);
    fclose(f);
    return val_nil();
}

static Value fs_exists(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)vm;
    if (argc < 1) return val_bool(false);
    struct stat st;
    return val_bool(stat(((ObjString *)args[0].as.o)->chars, &st) == 0);
}

static Value fs_is_dir(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)vm;
    if (argc < 1) return val_bool(false);
    struct stat st;
    return val_bool(stat(((ObjString *)args[0].as.o)->chars, &st) == 0 && S_ISDIR(st.st_mode));
}

static Value fs_list(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 1) { vm_runtime_error(vm, 0, "fs.list_dir(path)"); return val_nil(); }
    const char *path = ((ObjString *)args[0].as.o)->chars;
    DIR *d = opendir(path);
    if (!d) { vm_runtime_error(vm, 0, "cannot open directory '%s'", path); return val_nil(); }
    ObjArray *arr = vm_new_array(vm, 16);
    struct dirent *ent;
    while ((ent = readdir(d))) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        vm_array_push(vm, arr, val_obj((Obj *)vm_new_string_from(vm, ent->d_name)));
    }
    closedir(d);
    return val_obj((Obj *)arr);
}

static Value fs_mkdir(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 1) { vm_runtime_error(vm, 0, "fs.mkdir(path)"); return val_nil(); }
    const char *path = ((ObjString *)args[0].as.o)->chars;
    if (mkdir(path, 0755) != 0) vm_runtime_error(vm, 0, "cannot mkdir '%s'", path);
    return val_nil();
}

static Value fs_remove(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 1) { vm_runtime_error(vm, 0, "fs.remove(path)"); return val_nil(); }
    const char *path = ((ObjString *)args[0].as.o)->chars;
    if (remove(path) != 0) vm_runtime_error(vm, 0, "cannot remove '%s'", path);
    return val_nil();
}

static Value fs_rename(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 2) { vm_runtime_error(vm, 0, "fs.rename(from, to)"); return val_nil(); }
    if (rename(((ObjString *)args[0].as.o)->chars, ((ObjString *)args[1].as.o)->chars) != 0)
        vm_runtime_error(vm, 0, "cannot rename");
    return val_nil();
}

static Value fs_size(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)vm;
    if (argc < 1) return val_int(0);
    struct stat st;
    if (stat(((ObjString *)args[0].as.o)->chars, &st) != 0) return val_int(0);
    return val_int((i64)st.st_size);
}

static Value fs_cwd(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)args; (void)argc;
    char buf[4096];
    if (!getcwd(buf, sizeof(buf))) return val_obj((Obj *)vm_new_string_from(vm, ""));
    return val_obj((Obj *)vm_new_string_from(vm, buf));
}

/* ------------------------------------------------------------------ */
/* Native module: sys                                                  */
/* ------------------------------------------------------------------ */
static Value sys_args(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)args; (void)argc;
    ObjArray *arr = vm_new_array(vm, vm->sys_argc);
    for (int i = 0; i < vm->sys_argc; i++)
        vm_array_push(vm, arr, val_obj((Obj *)vm_new_string_from(vm, vm->sys_args[i])));
    return val_obj((Obj *)arr);
}

static Value sys_env(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)vm;
    if (argc < 1) return val_obj((Obj *)vm_new_string_from(vm, ""));
    const char *v = getenv(((ObjString *)args[0].as.o)->chars);
    return val_obj((Obj *)vm_new_string_from(vm, v ? v : ""));
}

static Value sys_set_env(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)vm;
    if (argc >= 2)
        setenv(((ObjString *)args[0].as.o)->chars, ((ObjString *)args[1].as.o)->chars, 1);
    return val_nil();
}

static Value sys_platform(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)args; (void)argc;
#if defined(__ANDROID__)
    return val_obj((Obj *)vm_new_string_from(vm, "android"));
#elif defined(__APPLE__)
    return val_obj((Obj *)vm_new_string_from(vm, "macos"));
#elif defined(_WIN32) || defined(_WIN64)
    return val_obj((Obj *)vm_new_string_from(vm, "windows"));
#else
    return val_obj((Obj *)vm_new_string_from(vm, "linux"));
#endif
}

static Value sys_exit(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc >= 1 && args[0].kind == VAL_INT) vm->exit_code = (int)args[0].as.i;
    vm->force_exit = true;
    return val_nil();
}

/* ------------------------------------------------------------------ */
/* Native module: time                                                 */
/* ------------------------------------------------------------------ */
static Value time_now_ms(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)args; (void)argc;
    return val_int((i64)vm_wall_ms());
}
static Value time_now(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)args; (void)argc;
    return val_float(vm_wall_ms() / 1000.0);
}
static Value time_mono(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)args; (void)argc;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return val_int((i64)((double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6));
}
static Value time_sleep(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    i64 ms = argc >= 1 && args[0].kind == VAL_INT ? args[0].as.i : 0;
    ObjFuture *fut = vm_new_future(vm);
    vm_add_timer(vm, vm_mono_ms() + (double)ms, fut);
    return val_obj((Obj *)fut);
}

/* ------------------------------------------------------------------ */
/* Native module: json                                                 */
/* ------------------------------------------------------------------ */
static void json_escape(StrBuf *sb, const char *s, int len) {
    sb_putc(sb, '"');
    for (int i = 0; i < len; i++) {
        char c = s[i];
        switch (c) {
        case '"': sb_append(sb, "\\\""); break;
        case '\\': sb_append(sb, "\\\\"); break;
        case '\n': sb_append(sb, "\\n"); break;
        case '\t': sb_append(sb, "\\t"); break;
        case '\r': sb_append(sb, "\\r"); break;
        default:
            if ((u8)c < 0x20) sb_printf(sb, "\\u%04x", c);
            else sb_putc(sb, c);
        }
    }
    sb_putc(sb, '"');
}

static void json_encode_value(VM *vm, Value v, StrBuf *sb, int depth) {
    if (depth > 32) { sb_append(sb, "null"); return; }
    switch (v.kind) {
    case VAL_NIL: sb_append(sb, "null"); break;
    case VAL_BOOL: sb_append(sb, v.as.b ? "true" : "false"); break;
    case VAL_INT: sb_printf(sb, "%lld", (long long)v.as.i); break;
    case VAL_FLOAT: sb_printf(sb, "%g", v.as.f); break;
    case VAL_OBJ: {
        Obj *o = v.as.o;
        if (o->kind == OBJ_STRING) {
            json_escape(sb, ((ObjString *)o)->chars, ((ObjString *)o)->len);
        } else if (o->kind == OBJ_ARRAY) {
            ObjArray *a = (ObjArray *)o;
            sb_putc(sb, '[');
            for (int i = 0; i < a->len; i++) {
                if (i) sb_putc(sb, ',');
                json_encode_value(vm, a->items[i], sb, depth + 1);
            }
            sb_putc(sb, ']');
        } else if (o->kind == OBJ_MAP) {
            ObjMap *m = (ObjMap *)o;
            sb_putc(sb, '{');
            bool first = true;
            for (int i = 0; i < m->order_len; i++) {
                MapEnt *e = &m->ents[m->order[i]];
                if (e->state != 1) continue;
                if (!first) sb_putc(sb, ',');
                first = false;
                if (e->key.kind == VAL_OBJ && e->key.as.o->kind == OBJ_STRING)
                    json_escape(sb, ((ObjString *)e->key.as.o)->chars, ((ObjString *)e->key.as.o)->len);
                else {
                    char *ks = val_to_string(vm, e->key);
                    sb_putc(sb, '"');
                    sb_append(sb, ks);
                    sb_putc(sb, '"');
                    free(ks);
                }
                sb_putc(sb, ':');
                json_encode_value(vm, e->val, sb, depth + 1);
            }
            sb_putc(sb, '}');
        } else {
            char *s = val_to_string(vm, v);
            json_escape(sb, s, (int)strlen(s));
            free(s);
        }
        break;
    }
    }
}

static Value json_encode(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    StrBuf sb; sb_init(&sb);
    json_encode_value(vm, argc > 0 ? args[0] : val_nil(), &sb, 0);
    Value r = val_obj((Obj *)vm_new_string(vm, sb.data ? sb.data : "", (int)sb.len));
    sb_free(&sb);
    return r;
}

typedef struct { const char *p; int len, pos; VM *vm; } JsonParser;

static void json_skip_ws(JsonParser *jp) {
    while (jp->pos < jp->len) {
        char c = jp->p[jp->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') jp->pos++;
        else break;
    }
}

static Value json_parse_value(JsonParser *jp, int depth);

static Value json_parse_string(JsonParser *jp) {
    StrBuf sb; sb_init(&sb);
    jp->pos++; /* opening quote */
    while (jp->pos < jp->len && jp->p[jp->pos] != '"') {
        char c = jp->p[jp->pos];
        if (c == '\\' && jp->pos + 1 < jp->len) {
            jp->pos++;
            char e = jp->p[jp->pos];
            switch (e) {
            case 'n': sb_putc(&sb, '\n'); break;
            case 't': sb_putc(&sb, '\t'); break;
            case 'r': sb_putc(&sb, '\r'); break;
            case 'b': sb_putc(&sb, '\b'); break;
            case 'f': sb_putc(&sb, '\f'); break;
            case '"': sb_putc(&sb, '"'); break;
            case '\\': sb_putc(&sb, '\\'); break;
            case '/': sb_putc(&sb, '/'); break;
            case 'u': {
                if (jp->pos + 4 < jp->len) {
                    char hex[5] = {jp->p[jp->pos+1], jp->p[jp->pos+2], jp->p[jp->pos+3], jp->p[jp->pos+4], 0};
                    long cp = strtol(hex, NULL, 16);
                    /* UTF-8 encode (BMP only) */
                    if (cp < 0x80) sb_putc(&sb, (char)cp);
                    else if (cp < 0x800) {
                        sb_putc(&sb, (char)(0xC0 | (cp >> 6)));
                        sb_putc(&sb, (char)(0x80 | (cp & 0x3F)));
                    } else {
                        sb_putc(&sb, (char)(0xE0 | (cp >> 12)));
                        sb_putc(&sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
                        sb_putc(&sb, (char)(0x80 | (cp & 0x3F)));
                    }
                    jp->pos += 4;
                }
                break;
            }
            default: sb_putc(&sb, e);
            }
            jp->pos++;
        } else {
            sb_putc(&sb, c);
            jp->pos++;
        }
    }
    jp->pos++; /* closing quote */
    Value r = val_obj((Obj *)vm_new_string(jp->vm, sb.data ? sb.data : "", (int)sb.len));
    sb_free(&sb);
    return r;
}

static Value json_parse_value(JsonParser *jp, int depth) {
    if (depth > 64) return val_nil();
    json_skip_ws(jp);
    if (jp->pos >= jp->len) return val_nil();
    char c = jp->p[jp->pos];
    if (c == '{') {
        jp->pos++;
        ObjMap *m = vm_new_map(jp->vm);
        json_skip_ws(jp);
        if (jp->pos < jp->len && jp->p[jp->pos] == '}') { jp->pos++; return val_obj((Obj *)m); }
        for (;;) {
            json_skip_ws(jp);
            if (jp->pos >= jp->len || jp->p[jp->pos] != '"') break;
            Value key = json_parse_string(jp);
            json_skip_ws(jp);
            if (jp->pos < jp->len && jp->p[jp->pos] == ':') jp->pos++;
            Value val = json_parse_value(jp, depth + 1);
            vm_map_set(jp->vm, m, key, val);
            json_skip_ws(jp);
            if (jp->pos < jp->len && jp->p[jp->pos] == ',') { jp->pos++; continue; }
            if (jp->pos < jp->len && jp->p[jp->pos] == '}') { jp->pos++; break; }
            break;
        }
        return val_obj((Obj *)m);
    }
    if (c == '[') {
        jp->pos++;
        ObjArray *arr = vm_new_array(jp->vm, 4);
        json_skip_ws(jp);
        if (jp->pos < jp->len && jp->p[jp->pos] == ']') { jp->pos++; return val_obj((Obj *)arr); }
        for (;;) {
            Value val = json_parse_value(jp, depth + 1);
            vm_array_push(jp->vm, arr, val);
            json_skip_ws(jp);
            if (jp->pos < jp->len && jp->p[jp->pos] == ',') { jp->pos++; continue; }
            if (jp->pos < jp->len && jp->p[jp->pos] == ']') { jp->pos++; break; }
            break;
        }
        return val_obj((Obj *)arr);
    }
    if (c == '"') return json_parse_string(jp);
    if (c == 't') { jp->pos += 4; return val_bool(true); }
    if (c == 'f') { jp->pos += 5; return val_bool(false); }
    if (c == 'n') { jp->pos += 4; return val_nil(); }
    /* number */
    {
        int start = jp->pos;
        bool is_float = false;
        while (jp->pos < jp->len) {
            char d = jp->p[jp->pos];
            if ((d >= '0' && d <= '9') || d == '-' || d == '+') jp->pos++;
            else if (d == '.' || d == 'e' || d == 'E') { is_float = true; jp->pos++; }
            else break;
        }
        char buf[64];
        int n = jp->pos - start;
        if (n > 63) n = 63;
        memcpy(buf, jp->p + start, (size_t)n);
        buf[n] = 0;
        if (is_float) return val_float(strtod(buf, NULL));
        return val_int(strtoll(buf, NULL, 10));
    }
}

static Value json_decode(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self;
    if (argc < 1 || args[0].kind != VAL_OBJ || args[0].as.o->kind != OBJ_STRING) {
        vm_runtime_error(vm, 0, "json.decode(text: String)");
        return val_nil();
    }
    ObjString *s = (ObjString *)args[0].as.o;
    JsonParser jp = { s->chars, s->len, 0, vm };
    Value r = json_parse_value(&jp, 0);
    return r;
}

/* ------------------------------------------------------------------ */
/* Native module: math                                                 */
/* ------------------------------------------------------------------ */
#define MATH1(name, expr)                                                   \
    static Value math_##name(VM *vm, ObjNative *self, Value *args, int argc) { \
        (void)self; (void)argc; (void)vm;                                   \
        f64 x = argc > 0 && args[0].kind == VAL_INT ? (f64)args[0].as.i :   \
                argc > 0 && args[0].kind == VAL_FLOAT ? args[0].as.f : 0;   \
        return (expr);                                                      \
    }

MATH1(sqrt, val_float(sqrt(x)))
MATH1(floor, val_int((i64)floor(x)))
MATH1(ceil, val_int((i64)ceil(x)))
MATH1(abs, val_float(fabs(x)))
MATH1(sin, val_float(sin(x)))
MATH1(cos, val_float(cos(x)))
MATH1(tan, val_float(tan(x)))
MATH1(log, val_float(log(x)))
MATH1(log2, val_float(log2(x)))
MATH1(log10, val_float(log10(x)))
MATH1(round, val_int((i64)llround(x)))
MATH1(random, val_float((f64)rand() / (f64)RAND_MAX))

static Value math_pow(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)argc; (void)vm;
    f64 x = argc > 0 && args[0].kind == VAL_INT ? (f64)args[0].as.i : argc > 0 ? args[0].as.f : 0;
    f64 y = argc > 1 && args[1].kind == VAL_INT ? (f64)args[1].as.i : argc > 1 ? args[1].as.f : 0;
    return val_float(pow(x, y));
}
static Value math_absi(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)argc; (void)vm;
    i64 x = argc > 0 && args[0].kind == VAL_INT ? args[0].as.i : 0;
    return val_int(x < 0 ? -x : x);
}
static Value math_mini(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)argc; (void)vm;
    i64 a = argc > 0 && args[0].kind == VAL_INT ? args[0].as.i : 0;
    i64 b = argc > 1 && args[1].kind == VAL_INT ? args[1].as.i : 0;
    return val_int(a < b ? a : b);
}
static Value math_maxi(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)argc; (void)vm;
    i64 a = argc > 0 && args[0].kind == VAL_INT ? args[0].as.i : 0;
    i64 b = argc > 1 && args[1].kind == VAL_INT ? args[1].as.i : 0;
    return val_int(a > b ? a : b);
}
static Value math_min(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)argc; (void)vm;
    f64 a = argc > 0 && args[0].kind == VAL_INT ? (f64)args[0].as.i : argc > 0 ? args[0].as.f : 0;
    f64 b = argc > 1 && args[1].kind == VAL_INT ? (f64)args[1].as.i : argc > 1 ? args[1].as.f : 0;
    return val_float(a < b ? a : b);
}
static Value math_max(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)argc; (void)vm;
    f64 a = argc > 0 && args[0].kind == VAL_INT ? (f64)args[0].as.i : argc > 0 ? args[0].as.f : 0;
    f64 b = argc > 1 && args[1].kind == VAL_INT ? (f64)args[1].as.i : argc > 1 ? args[1].as.f : 0;
    return val_float(a > b ? a : b);
}
static Value math_pi(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)args; (void)argc; (void)vm;
    return val_float(3.14159265358979323846);
}
static Value math_e(VM *vm, ObjNative *self, Value *args, int argc) {
    (void)self; (void)args; (void)argc; (void)vm;
    return val_float(2.71828182845904523536);
}

/* ------------------------------------------------------------------ */
/* Module registry.                                                    */
/* ------------------------------------------------------------------ */
ObjModule *natives_native_module(VM *vm, const char *name) {
    ObjModule *m = vm_new_module(vm, name);
    m->bc = NULL;
#define ADD(n, fn, arity, variadic) \
    env_set(&m->globals, n, val_obj((Obj *)vm_new_native(vm, n, fn, arity, variadic)))
    if (strcmp(name, "fs") == 0) {
        ADD("read_file", fs_read, 1, false);
        ADD("write_file", fs_write, 2, false);
        ADD("append_file", fs_append, 2, false);
        ADD("exists", fs_exists, 1, false);
        ADD("is_dir", fs_is_dir, 1, false);
        ADD("list_dir", fs_list, 1, false);
        ADD("mkdir", fs_mkdir, 1, false);
        ADD("remove", fs_remove, 1, false);
        ADD("rename", fs_rename, 2, false);
        ADD("file_size", fs_size, 1, false);
        ADD("cwd", fs_cwd, 0, false);
    } else if (strcmp(name, "sys") == 0) {
        ADD("args", sys_args, 0, false);
        ADD("env", sys_env, 1, false);
        ADD("set_env", sys_set_env, 2, false);
        ADD("platform", sys_platform, 0, false);
        ADD("exit", sys_exit, 1, false);
    } else if (strcmp(name, "time") == 0) {
        ADD("now_ms", time_now_ms, 0, false);
        ADD("now", time_now, 0, false);
        ADD("monotonic_ms", time_mono, 0, false);
        ADD("sleep", time_sleep, 1, false);
    } else if (strcmp(name, "json") == 0) {
        ADD("encode", json_encode, 1, false);
        ADD("decode", json_decode, 1, false);
    } else if (strcmp(name, "math") == 0) {
        ADD("sqrt", math_sqrt, 1, false);
        ADD("pow", math_pow, 2, false);
        ADD("floor", math_floor, 1, false);
        ADD("ceil", math_ceil, 1, false);
        ADD("abs", math_abs, 1, false);
        ADD("absi", math_absi, 1, false);
        ADD("min", math_min, 2, false);
        ADD("max", math_max, 2, false);
        ADD("mini", math_mini, 2, false);
        ADD("maxi", math_maxi, 2, false);
        ADD("sin", math_sin, 1, false);
        ADD("cos", math_cos, 1, false);
        ADD("tan", math_tan, 1, false);
        ADD("log", math_log, 1, false);
        ADD("log2", math_log2, 1, false);
        ADD("log10", math_log10, 1, false);
        ADD("round", math_round, 1, false);
        ADD("pi", math_pi, 0, false);
        ADD("e", math_e, 0, false);
        ADD("random", math_random, 0, false);
    } else {
        /* unknown native module: leave the object for the GC */
        return NULL;
    }
#undef ADD
    vm_register_module(vm, m);
    return m;
}


