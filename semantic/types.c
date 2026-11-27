/*
 * Farx - Semantic types: construction, printing, equality and
 * compatibility rules, plus the export tables of the native stdlib.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "sema.h"

static SType g_int = { TY_INT };
static SType g_float = { TY_FLOAT };
static SType g_string = { TY_STRING };
static SType g_bool = { TY_BOOL };
static SType g_void = { TY_VOID };
static SType g_nil = { TY_NIL };
static SType g_any = { TY_ANY };
static SType g_error = { TY_ERROR };
static SType g_range = { TY_RANGE };
static SType g_module = { TY_MODULE };

SType *ty_int(void)    { return &g_int; }
SType *ty_float(void)  { return &g_float; }
SType *ty_string(void) { return &g_string; }
SType *ty_bool(void)   { return &g_bool; }
SType *ty_void(void)   { return &g_void; }
SType *ty_nil(void)    { return &g_nil; }
SType *ty_any(void)    { return &g_any; }
SType *ty_error(void)  { return &g_error; }
SType *ty_range(Arena *a) { (void)a; return &g_range; }
SType *ty_module(void) { return &g_module; }

SType *ty_array(SType *elem, Arena *a) {
    SType *t = arena_alloc(a, sizeof(SType));
    t->kind = TY_ARRAY;
    t->elem = elem;
    return t;
}
SType *ty_map(SType *k, SType *v, Arena *a) {
    SType *t = arena_alloc(a, sizeof(SType));
    t->kind = TY_MAP;
    t->key = k;
    t->elem = v;
    return t;
}
SType *ty_future(SType *v, Arena *a) {
    SType *t = arena_alloc(a, sizeof(SType));
    t->kind = TY_FUTURE;
    t->elem = v;
    return t;
}
SType *ty_fn(SType **params, int n, SType *ret, bool is_async, Arena *a) {
    SType *t = arena_alloc(a, sizeof(SType));
    t->kind = TY_FN;
    t->params = params;
    t->param_count = n;
    t->elem = ret;
    t->is_async = is_async;
    return t;
}
typedef struct TyCacheEntry { void *decl; SType *ty; } TyCacheEntry;
static TyCacheEntry g_cache[512];
static int g_cache_n = 0;
static Arena *g_cache_arena = NULL;

void ty_set_cache_arena(Arena *a) { g_cache_arena = a; }

SType *ty_class_in(ClassDecl *c, Arena *a) {
    for (int i = 0; i < g_cache_n; i++)
        if (g_cache[i].decl == (void *)c) return g_cache[i].ty;
    SType *t = arena_alloc(a, sizeof(SType));
    t->kind = TY_CLASS;
    t->cls = c;
    if (g_cache_n < 512) {
        g_cache[g_cache_n].decl = (void *)c;
        g_cache[g_cache_n].ty = t;
        g_cache_n++;
    }
    return t;
}
SType *ty_struct_in(StructDecl *s, Arena *a) {
    for (int i = 0; i < g_cache_n; i++)
        if (g_cache[i].decl == (void *)s) return g_cache[i].ty;
    SType *t = arena_alloc(a, sizeof(SType));
    t->kind = TY_STRUCT;
    t->st = s;
    if (g_cache_n < 512) {
        g_cache[g_cache_n].decl = (void *)s;
        g_cache[g_cache_n].ty = t;
        g_cache_n++;
    }
    return t;
}
SType *ty_var(const char *name) {
    /* keyed cache */
    static struct { const char *n; SType *t; } vars[256];
    static int vn = 0;
    for (int i = 0; i < vn; i++)
        if (strcmp(vars[i].n, name) == 0) return vars[i].t;
    SType *t = g_cache_arena ? arena_alloc(g_cache_arena, sizeof(SType)) : xmalloc(sizeof(SType));
    t->kind = TY_VAR;
    t->generic_name = name;
    if (vn < 256) {
        vars[vn].n = name;
        vars[vn].t = t;
        vn++;
    }
    return t;
}

const char *ty_name(const SType *t, Arena *scratch) {
    if (!t) return "<invalid>";
    switch (t->kind) {
    case TY_INT: return "Int";
    case TY_FLOAT: return "Float";
    case TY_STRING: return "String";
    case TY_BOOL: return "Bool";
    case TY_VOID: return "Void";
    case TY_NIL: return "Nil";
    case TY_ANY: return "Any";
    case TY_RANGE: return "Range";
    case TY_MODULE: return "Module";
    case TY_ERROR: return "<error>";
    case TY_ARRAY: {
        StrBuf sb; sb_init(&sb);
        sb_printf(&sb, "Array<%s>", ty_name(t->elem, scratch));
        return sb_drain(scratch, &sb);
    }
    case TY_MAP: {
        StrBuf sb; sb_init(&sb);
        sb_printf(&sb, "Map<%s, %s>", ty_name(t->key, scratch), ty_name(t->elem, scratch));
        return sb_drain(scratch, &sb);
    }
    case TY_FUTURE: {
        StrBuf sb; sb_init(&sb);
        sb_printf(&sb, "Future<%s>", ty_name(t->elem, scratch));
        return sb_drain(scratch, &sb);
    }
    case TY_FN: {
        StrBuf sb; sb_init(&sb);
        sb_printf(&sb, "Fn(");
        for (int i = 0; i < t->param_count; i++)
            sb_printf(&sb, "%s%s", i ? ", " : "", ty_name(t->params[i], scratch));
        sb_printf(&sb, ") -> %s", ty_name(t->elem, scratch));
        return sb_drain(scratch, &sb);
    }
    case TY_CLASS: return t->cls ? t->cls->name : "<class>";
    case TY_STRUCT: return t->st ? t->st->name : "<struct>";
    case TY_VAR: {
        StrBuf sb; sb_init(&sb);
        sb_printf(&sb, "'%s", t->generic_name);
        return sb_drain(scratch, &sb);
    }
    }
    return "?";
}

/* Structural equality. */
bool ty_equal(const SType *a, const SType *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    if (a->kind == TY_ERROR || b->kind == TY_ERROR) return true; /* damp cascades */
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case TY_ARRAY: return ty_equal(a->elem, b->elem);
    case TY_MAP: return ty_equal(a->key, b->key) && ty_equal(a->elem, b->elem);
    case TY_FUTURE: return ty_equal(a->elem, b->elem);
    case TY_FN:
        if (a->param_count != b->param_count) return false;
        for (int i = 0; i < a->param_count; i++)
            if (!ty_equal(a->params[i], b->params[i])) return false;
        return ty_equal(a->elem, b->elem);
    case TY_CLASS: return a->cls == b->cls;
    case TY_STRUCT: return a->st == b->st;
    case TY_VAR: return strcmp(a->generic_name, b->generic_name) == 0;
    default: return true;
    }
}

/* May `src` be assigned where `dst` is expected? */
bool ty_assignable(const SType *dst, const SType *src) {
    if (!dst || !src) return true;
    if (dst->kind == TY_ERROR || src->kind == TY_ERROR) return true;
    if (ty_equal(dst, src)) return true;
    if (dst->kind == TY_ANY) return true;
    if (dst->kind == TY_FLOAT && src->kind == TY_INT) return true; /* widening */
    if (dst->kind == TY_VAR || src->kind == TY_VAR) return true;   /* generics */
    if (dst->kind == TY_ARRAY && src->kind == TY_ARRAY)
        return dst->elem->kind == TY_ANY || src->elem->kind == TY_ANY ||
               ty_assignable(dst->elem, src->elem);
    if (dst->kind == TY_MAP && src->kind == TY_MAP)
        return (dst->elem->kind == TY_ANY || src->elem->kind == TY_ANY ||
                ty_assignable(dst->elem, src->elem)) &&
               (dst->key->kind == TY_ANY || src->key->kind == TY_ANY ||
                ty_assignable(dst->key, src->key));
    if (dst->kind == TY_CLASS && src->kind == TY_CLASS)
        return sema_class_extends(src->cls, dst->cls);
    if (dst->kind == TY_FN && src->kind == TY_FN) return ty_equal(dst, src);
    return false;
}

bool sema_class_extends(ClassDecl *c, ClassDecl *ancestor) {
    if (!c || !ancestor) return false;
    if (c == ancestor) return true;
    /* walk up using the name; registry resolution is done by caller
       via resolved super decl cached on the decl */
    ClassDecl *cur = c;
    int hops = 0;
    while (cur && hops++ < 64) {
        if (cur == ancestor) return true;
        cur = cur->resolved_super;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Native module export tables.                                        */
/* ------------------------------------------------------------------ */
typedef struct { const char *name; const char *sig; } NativeSig;

/* sig format: "name(params)->ret" with base type words */
static const NativeSig NAT_FS[] = {
    {"read_file", "(String)->String"},
    {"write_file", "(String, String)->Void"},
    {"append_file", "(String, String)->Void"},
    {"exists", "(String)->Bool"},
    {"is_dir", "(String)->Bool"},
    {"list_dir", "(String)->Array<String>"},
    {"mkdir", "(String)->Void"},
    {"remove", "(String)->Void"},
    {"rename", "(String, String)->Void"},
    {"file_size", "(String)->Int"},
    {"cwd", "()->String"},
    {NULL, NULL}
};
static const NativeSig NAT_SYS[] = {
    {"args", "()->Array<String>"},
    {"env", "(String)->String"},
    {"set_env", "(String, String)->Void"},
    {"platform", "()->String"},
    {"exit", "(Int)->Void"},
    {NULL, NULL}
};
static const NativeSig NAT_TIME[] = {
    {"now_ms", "()->Int"},
    {"now", "()->Float"},
    {"monotonic_ms", "()->Int"},
    {"sleep", "(Int)->Void"}, /* async native; marked async below */
    {NULL, NULL}
};
static const NativeSig NAT_JSON[] = {
    {"encode", "(Any)->String"},
    {"decode", "(String)->Any"},
    {NULL, NULL}
};
static const NativeSig NAT_HTTP[] = {
    {"get", "(String)->Response"},   /* async */
    {"post", "(String, String)->Response"}, /* async */
    {NULL, NULL}
};
static const NativeSig NAT_NET[] = {
    {"tcp_connect", "(String, Int)->TcpSocket"}, /* async */
    {"tcp_listen", "(String, Int)->TcpListener"},
    {NULL, NULL}
};
static const NativeSig NAT_MATH[] = {
    {"sqrt", "(Float)->Float"}, {"pow", "(Float, Float)->Float"},
    {"floor", "(Float)->Int"}, {"ceil", "(Float)->Int"},
    {"abs", "(Float)->Float"}, {"absi", "(Int)->Int"},
    {"min", "(Float, Float)->Float"}, {"max", "(Float, Float)->Float"},
    {"mini", "(Int, Int)->Int"}, {"maxi", "(Int, Int)->Int"},
    {"sin", "(Float)->Float"}, {"cos", "(Float)->Float"}, {"tan", "(Float)->Float"},
    {"log", "(Float)->Float"}, {"log2", "(Float)->Float"}, {"log10", "(Float)->Float"},
    {"round", "(Float)->Int"},
    {"pi", "()->Float"}, {"e", "()->Float"},
    {"random", "()->Float"},
    {NULL, NULL}
};

static const struct { const char *name; const NativeSig *sigs; } NATIVE_TABLE[] = {
    {"fs", NAT_FS}, {"sys", NAT_SYS}, {"time", NAT_TIME},
    {"json", NAT_JSON}, {"http", NAT_HTTP}, {"net", NAT_NET}, {"math", NAT_MATH},
    {NULL, NULL}
};

bool sema_is_native_module(const char *name) {
    for (int i = 0; NATIVE_TABLE[i].name; i++)
        if (strcmp(NATIVE_TABLE[i].name, name) == 0) return true;
    return false;
}

static SType *parse_base_type(const char **p, Arena *a);

static SType *parse_sig_type(const char **p, Arena *a) {
    SType *t = parse_base_type(p, a);
    return t;
}

static void skip_ws(const char **p) { while (**p == ' ') (*p)++; }

static SType *parse_base_type(const char **p, Arena *a) {
    skip_ws(p);
    const char *s = *p;
    size_t n = 0;
    while (s[n] && s[n] != ',' && s[n] != ')' && s[n] != '>') n++;
    const char *name = arena_strndup(a, s, n);
    *p += n;
    if (strcmp(name, "Int") == 0) return ty_int();
    if (strcmp(name, "Float") == 0) return ty_float();
    if (strcmp(name, "String") == 0) return ty_string();
    if (strcmp(name, "Bool") == 0) return ty_bool();
    if (strcmp(name, "Void") == 0) return ty_void();
    if (strcmp(name, "Any") == 0) return ty_any();
    if (strcmp(name, "Range") == 0) return ty_range(a);
    if (strncmp(name, "Array", 5) == 0) {
        if (**p == '<') {
            (*p)++;
            SType *el = parse_sig_type(p, a);
            skip_ws(p);
            if (**p == '>') (*p)++;
            return ty_array(el, a);
        }
        return ty_array(ty_any(), a);
    }
    if (strncmp(name, "Map", 3) == 0 && **p == '<') {
        (*p)++;
        SType *k = parse_sig_type(p, a);
        skip_ws(p);
        if (**p == ',') (*p)++;
        SType *v = parse_sig_type(p, a);
        skip_ws(p);
        if (**p == '>') (*p)++;
        return ty_map(k, v, a);
    }
    if (strncmp(name, "Future", 6) == 0 && **p == '<') {
        (*p)++;
        SType *v = parse_sig_type(p, a);
        skip_ws(p);
        if (**p == '>') (*p)++;
        return ty_future(v, a);
    }
    return ty_any();
}

/* Parse "(A, B)->C" into an Fn type. */
static SType *sig_to_fn(const char *sig, bool is_async, Arena *a) {
    const char *p = sig;
    skip_ws(&p);
    if (*p != '(') return ty_any();
    p++;
    SType *params[32];
    int np = 0;
    skip_ws(&p);
    if (*p != ')') {
        do {
            if (np < 32) params[np++] = parse_sig_type(&p, a);
            skip_ws(&p);
        } while (*p == ',' && p++);
    }
    if (*p == ')') p++;
    skip_ws(&p);
    SType *ret = ty_void();
    if (strncmp(p, "->", 2) == 0) {
        p += 2;
        ret = parse_sig_type(&p, a);
    }
    /* copy into the arena: the stack array dies at return */
    SType **heap = NULL;
    if (np > 0) {
        heap = arena_alloc(a, sizeof(SType *) * (size_t)np);
        memcpy(heap, params, sizeof(SType *) * (size_t)np);
    }
    return ty_fn(heap, np, ret, is_async, a);
}

SType *sm_sig_to_fn_pub(const char *sig, bool is_async, Arena *a) {
    return sig_to_fn(sig, is_async, a);
}

SemaModule *sema_native_module(const char *name, Arena *a) {
    for (int i = 0; NATIVE_TABLE[i].name; i++) {
        if (strcmp(NATIVE_TABLE[i].name, name) != 0) continue;
        SemaModule *m = arena_alloc(a, sizeof(SemaModule));
        m->name = NATIVE_TABLE[i].name;
        SemaSymbol *head = NULL;
        for (const NativeSig *s = NATIVE_TABLE[i].sigs; s->name; s++) {
            SemaSymbol *sym = arena_alloc(a, sizeof(SemaSymbol));
            bool is_async = strcmp(name, "time") == 0 && strcmp(s->name, "sleep") == 0;
            is_async = is_async || (strcmp(name, "http") == 0) ||
                       (strcmp(name, "net") == 0 && strcmp(s->name, "tcp_connect") == 0);
            sym->name = s->name;
            sym->ty = sig_to_fn(s->sig, is_async, a);
            sym->kind = DK_BUILTIN;
            sym->decl = NULL;
            sym->next = head;
            head = sym;
        }
        /* special native classes: http.Response, net.TcpSocket/TcpListener */
        if (strcmp(name, "http") == 0) {
            SemaSymbol *sym = arena_alloc(a, sizeof(SemaSymbol));
            sym->name = "Response";
            SType *t = arena_alloc(a, sizeof(SType));
            t->kind = TY_ANY; /* native class instance; fields accessed dynamically */
            sym->ty = t;
            sym->kind = DK_BUILTIN;
            sym->decl = NULL;
            sym->next = head;
            head = sym;
        }
        if (strcmp(name, "net") == 0) {
            const char *names[] = {"TcpSocket", "TcpListener"};
            for (int k = 0; k < 2; k++) {
                SemaSymbol *sym = arena_alloc(a, sizeof(SemaSymbol));
                sym->name = names[k];
                SType *t = arena_alloc(a, sizeof(SType));
                t->kind = TY_ANY;
                sym->ty = t;
                sym->kind = DK_BUILTIN;
                sym->decl = NULL;
                sym->next = head;
                head = sym;
            }
        }
        m->exports = head;
        return m;
    }
    return NULL;
}
