/*
 * Farx - Bytecode module: construction, (de)serialization and the
 * built-in disassembler.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "bytecode.h"

BcModule *bc_module_new(void) {
    BcModule *m = xmalloc(sizeof(BcModule));
    memset(m, 0, sizeof(BcModule));
    return m;
}

/* ------------------------------------------------------------------ */
/* Line table.                                                         */
/* ------------------------------------------------------------------ */
u32 bc_line_for(const BcFn *fn, u32 offset) {
    if (!fn || fn->line_count == 0) return 0;
    int lo = 0, hi = fn->line_count - 1;
    int best = 0;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (fn->line_offsets[mid] <= offset) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    return fn->line_values[best];
}

/* ------------------------------------------------------------------ */
/* Byte writer / reader.                                               */
/* ------------------------------------------------------------------ */
typedef struct { u8 *data; size_t len, cap; } W;

static void w_u8(W *w, u8 v) {
    if (w->len + 1 > w->cap) { w->cap = w->cap ? w->cap * 2 : 256; w->data = xrealloc(w->data, w->cap); }
    w->data[w->len++] = v;
}
static void w_bytes(W *w, const void *p, size_t n) {
    for (size_t i = 0; i < n; i++) w_u8(w, ((const u8 *)p)[i]);
}
static void w_u16(W *w, u16 v) { w_u8(w, (u8)(v & 0xff)); w_u8(w, (u8)(v >> 8)); }
static void w_u32(W *w, u32 v) {
    w_u8(w, (u8)(v & 0xff)); w_u8(w, (u8)((v >> 8) & 0xff));
    w_u8(w, (u8)((v >> 16) & 0xff)); w_u8(w, (u8)((v >> 24) & 0xff));
}
static void w_u64(W *w, u64 v) {
    for (int i = 0; i < 8; i++) w_u8(w, (u8)((v >> (i * 8)) & 0xff));
}
static void w_f64(W *w, f64 v) {
    u64 bits;
    memcpy(&bits, &v, 8);
    w_u64(w, bits);
}
static void w_str(W *w, const char *s) {
    size_t n = s ? strlen(s) : 0;
    w_u32(w, (u32)n);
    w_bytes(w, s, n);
}

typedef struct { const u8 *p; size_t len, pos; bool ok; } R;

static u8 r_u8(R *r) {
    if (!r->ok || r->pos + 1 > r->len) { r->ok = false; return 0; }
    return r->p[r->pos++];
}
static u16 r_u16(R *r) { u16 lo = r_u8(r), hi = r_u8(r); return (u16)(lo | (hi << 8)); }
static u32 r_u32(R *r) {
    u32 a = r_u8(r), b = r_u8(r), c = r_u8(r), d = r_u8(r);
    return a | (b << 8) | (c << 16) | ((u32)d << 24);
}
static u64 r_u64(R *r) {
    u64 v = 0;
    for (int i = 0; i < 8; i++) v |= (u64)r_u8(r) << (i * 8);
    return v;
}
static f64 r_f64(R *r) {
    u64 bits = r_u64(r);
    f64 v;
    memcpy(&v, &bits, 8);
    return v;
}
static char *r_str(R *r) {
    u32 n = r_u32(r);
    if (!r->ok || r->pos + n > r->len) { r->ok = false; return NULL; }
    char *s = xmalloc((size_t)n + 1);
    memcpy(s, r->p + r->pos, n);
    s[n] = 0;
    r->pos += n;
    return s;
}

u8 *bc_serialize(const BcModule *m, size_t *out_len) {
    W w;
    memset(&w, 0, sizeof(w));
    w_bytes(&w, FARX_BC_MAGIC, 8);
    w_u32(&w, 1); /* format version */
    w_str(&w, m->module_name);
    w_str(&w, m->file);

    /* constants */
    w_u32(&w, (u32)m->const_count);
    for (int i = 0; i < m->const_count; i++) {
        BcConst *c = &m->consts[i];
        w_u8(&w, (u8)c->kind);
        if (c->kind == 0) w_str(&w, c->s);
        else if (c->kind == 1) { w_u64(&w, (u64)c->i); }
        else w_f64(&w, c->f);
    }

    /* functions */
    w_u32(&w, (u32)m->fn_count);
    for (int i = 0; i < m->fn_count; i++) {
        BcFn *f = m->fns[i];
        w_str(&w, f->name);
        w_str(&w, f->file);
        w_u16(&w, (u16)f->arity);
        w_u16(&w, (u16)f->nslots);
        w_u16(&w, (u16)f->nupvals);
        w_u8(&w, (u8)(f->is_async ? 1 : 0));
        w_u8(&w, (u8)(f->is_method ? 1 : 0));
        w_u32(&w, (u32)f->code_len);
        w_bytes(&w, f->code, (size_t)f->code_len);
        w_u32(&w, (u32)f->line_count);
        for (int k = 0; k < f->line_count; k++) {
            w_u32(&w, f->line_offsets[k]);
            w_u32(&w, f->line_values[k]);
        }
    }

    /* classes */
    w_u32(&w, (u32)m->class_count);
    for (int i = 0; i < m->class_count; i++) {
        BcClass *c = m->classes[i];
        w_str(&w, c->name);
        w_str(&w, c->super_name);
        w_u8(&w, (u8)(c->is_struct ? 1 : 0));
        w_u16(&w, (u16)c->field_count);
        for (int k = 0; k < c->field_count; k++) {
            w_str(&w, c->field_names[k]);

            w_u32(&w, (u32)(i32)c->field_default_fn[k]);
        }
        w_u16(&w, (u16)c->method_count);
        for (int k = 0; k < c->method_count; k++) {
            w_str(&w, c->method_names[k]);
            w_u16(&w, (u16)c->method_fns[k]);
        }
    }

    if (out_len) *out_len = w.len;
    return w.data;
}

BcModule *bc_deserialize(const u8 *data, size_t len) {
    R r = { data, len, 0, true };
    char magic[9];
    for (int i = 0; i < 8; i++) magic[i] = (char)r_u8(&r);
    magic[8] = 0;
    if (!r.ok || strcmp(magic, FARX_BC_MAGIC) != 0) return NULL;
    u32 version = r_u32(&r);
    if (version != 1 || !r.ok) return NULL;

    BcModule *m = bc_module_new();
    m->module_name = r_str(&r);
    m->file = r_str(&r);
    if (!r.ok) goto fail;

    u32 nconsts = r_u32(&r);
    m->consts = xmalloc(sizeof(BcConst) * (size_t)(nconsts ? nconsts : 1));
    m->const_count = (int)nconsts;
    for (u32 i = 0; i < nconsts; i++) {
        u8 kind = r_u8(&r);
        BcConst c = {0, 0, 0, NULL};
        if (kind == 0) c.s = r_str(&r);
        else if (kind == 1) c.i = (i64)r_u64(&r);
        else if (kind == 2) c.f = r_f64(&r);
        c.kind = kind;
        m->consts[i] = c;
        if (!r.ok) goto fail;
    }

    u32 nfns = r_u32(&r);
    m->fns = xmalloc(sizeof(BcFn *) * (size_t)(nfns ? nfns : 1));
    m->fn_count = (int)nfns;
    for (u32 i = 0; i < nfns; i++) {
        BcFn *f = xmalloc(sizeof(BcFn));
        memset(f, 0, sizeof(BcFn));
        f->name = r_str(&r);
        f->file = r_str(&r);
        f->arity = r_u16(&r);
        f->nslots = r_u16(&r);
        f->nupvals = r_u16(&r);
        f->is_async = r_u8(&r) == 1;
        f->is_method = r_u8(&r) == 1;
        u32 clen = r_u32(&r);
        if (!r.ok || r.pos + clen > r.len) goto fail;
        f->code = xmalloc(clen ? clen : 1);
        memcpy(f->code, r.p + r.pos, clen);
        r.pos += clen;
        f->code_len = (int)clen;
        u32 nlines = r_u32(&r);
        f->line_offsets = xmalloc(sizeof(u32) * (size_t)(nlines ? nlines : 1));
        f->line_values = xmalloc(sizeof(u32) * (size_t)(nlines ? nlines : 1));
        f->line_count = (int)nlines;
        for (u32 k = 0; k < nlines; k++) {
            f->line_offsets[k] = r_u32(&r);
            f->line_values[k] = r_u32(&r);
        }
        m->fns[i] = f;
        if (!r.ok) goto fail;
    }

    u32 ncls = r_u32(&r);
    m->classes = xmalloc(sizeof(BcClass *) * (size_t)(ncls ? ncls : 1));
    m->class_count = (int)ncls;
    for (u32 i = 0; i < ncls; i++) {
        BcClass *c = xmalloc(sizeof(BcClass));
        memset(c, 0, sizeof(BcClass));
        c->name = r_str(&r);
        c->super_name = r_str(&r);
        c->is_struct = r_u8(&r) == 1;
        u16 nf = r_u16(&r);
        c->field_count = nf;
        c->field_names = xmalloc(sizeof(char *) * (size_t)(nf ? nf : 1));
        c->field_default_fn = xmalloc(sizeof(int) * (size_t)(nf ? nf : 1));
        for (u16 k = 0; k < nf; k++) {
            c->field_names[k] = r_str(&r);
            c->field_default_fn[k] = (i32)r_u32(&r);
        }
        u16 nm = r_u16(&r);
        c->method_count = nm;
        c->method_names = xmalloc(sizeof(char *) * (size_t)(nm ? nm : 1));
        c->method_fns = xmalloc(sizeof(int) * (size_t)(nm ? nm : 1));
        for (u16 k = 0; k < nm; k++) {
            c->method_names[k] = r_str(&r);
            c->method_fns[k] = (int)r_u16(&r);
        }
        c->self_index = (int)i;
        m->classes[i] = c;
        if (!r.ok) goto fail;
    }
    if (!r.ok) goto fail;
    return m;

fail:
    bc_module_free(m);
    return NULL;
}

void bc_module_free(BcModule *m) {
    if (!m) return;
    for (int i = 0; i < m->fn_count; i++) {
        BcFn *f = m->fns[i];
        if (!f) continue;
        free(f->code);
        free(f->line_offsets);
        free(f->line_values);
        free(f);
    }
    free(m->fns);
    for (int i = 0; i < m->class_count; i++) {
        BcClass *c = m->classes[i];
        if (!c) continue;
        free(c->field_names);
        free(c->field_default_fn);
        free(c->method_names);
        free(c->method_fns);
        free(c);
    }
    free(m->classes);
    free(m->consts);
    free(m);
}

/* ------------------------------------------------------------------ */
/* Disassembler.                                                       */
/* ------------------------------------------------------------------ */
static const char *op_name(u8 op) {
    switch (op) {
    case BC_NOP: return "nop";
    case BC_LOAD_CONST: return "load_const";
    case BC_LOAD_NIL: return "load_nil";
    case BC_MOVE: return "move";
    case BC_LOAD_GLOBAL: return "load_global";
    case BC_SET_GLOBAL: return "set_global";
    case BC_ADD: return "add";
    case BC_SUB: return "sub";
    case BC_MUL: return "mul";
    case BC_DIV: return "div";
    case BC_MOD: return "mod";
    case BC_POW: return "pow";
    case BC_EQ: return "eq";
    case BC_NEQ: return "neq";
    case BC_LT: return "lt";
    case BC_GT: return "gt";
    case BC_LTE: return "lte";
    case BC_GTE: return "gte";
    case BC_BAND: return "band";
    case BC_BOR: return "bor";
    case BC_BXOR: return "bxor";
    case BC_SHL: return "shl";
    case BC_SHR: return "shr";
    case BC_NEG: return "neg";
    case BC_NOT: return "not";
    case BC_BITNOT: return "bitnot";
    case BC_STR: return "str";
    case BC_IS: return "is";
    case BC_CAST: return "cast";
    case BC_JUMP: return "jump";
    case BC_JIF: return "jif";
    case BC_CALL: return "call";
    case BC_CALL_METHOD: return "call_method";
    case BC_CALL_SUPER: return "call_super";
    case BC_SUPER_INIT: return "super_init";
    case BC_RETURN: return "return";
    case BC_CLOSURE: return "closure";
    case BC_LOAD_UPVAL: return "load_upval";
    case BC_STORE_UPVAL: return "store_upval";
    case BC_CLOSE_UPVAL: return "close_upval";
    case BC_NEW_ARRAY: return "new_array";
    case BC_NEW_MAP: return "new_map";
    case BC_INDEX_GET: return "index_get";
    case BC_INDEX_SET: return "index_set";
    case BC_PROP_GET: return "prop_get";
    case BC_PROP_SET: return "prop_set";
    case BC_NEW_INSTANCE: return "new_instance";
    case BC_NEW_STRUCT: return "new_struct";
    case BC_CLASS_DEF: return "class_def";
    case BC_RANGE: return "range";
    case BC_THROW: return "throw";
    case BC_RETHROW: return "rethrow";
    case BC_TRY_ENTER: return "try_enter";
    case BC_TRY_EXIT: return "try_exit";
    case BC_FINALLY_RESUME: return "finally_resume";
    case BC_BREAK: return "break";
    case BC_CONTINUE: return "continue";
    case BC_FOR_INIT: return "for_init";
    case BC_FOR_NEXT: return "for_next";
    case BC_ARR_REST: return "arr_rest";
    case BC_IMPORT: return "import";
    }
    return "?";
}

void bc_disassemble(const BcModule *m, FILE *out) {
    for (int fi = 0; fi < m->fn_count; fi++) {
        BcFn *f = m->fns[fi];
        fprintf(out, "== fn %s (arity=%d slots=%d%s) ==\n", f->name, f->arity,
                f->nslots, f->is_async ? " async" : "");
        u32 i = 0;
        while (i < (u32)f->code_len) {
            u8 op = f->code[i];
            fprintf(out, "  %4u  %-13s", i, op_name(op));
            u32 line = bc_line_for(f, i);
            switch (op) {
            case BC_LOAD_CONST: case BC_LOAD_GLOBAL: case BC_IS: case BC_CAST: {
                u16 a = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 b = f->code[i + 3] | (f->code[i + 4] << 8);
                if (op == BC_LOAD_CONST) {
                    BcConst *c = &m->consts[b];
                    if (c->kind == 0) fprintf(out, " r%d  \"%s\"", a, c->s);
                    else if (c->kind == 1) fprintf(out, " r%d  %lld", a, (long long)c->i);
                    else fprintf(out, " r%d  %g", a, c->f);
                } else fprintf(out, " r%d %d", a, b);
                i += 5;
                break;
            }
            case BC_LOAD_NIL: case BC_NEG: case BC_NOT: case BC_BITNOT:
            case BC_RETURN: {
                u16 a = f->code[i + 1] | (f->code[i + 2] << 8);
                fprintf(out, " r%d", a);
                i += 3;
                break;
            }
            case BC_STR:
            case BC_MOVE: case BC_LOAD_UPVAL: case BC_IMPORT: {
                u16 a = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 b = f->code[i + 3] | (f->code[i + 4] << 8);
                fprintf(out, " r%d r%d", a, b);
                i += 5;
                break;
            }
            case BC_CLOSURE: {
                u16 d = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 fni = f->code[i + 3] | (f->code[i + 4] << 8);
                u8 nup = f->code[i + 5];
                fprintf(out, " r%d -> fn%d (%d upvals)", d, fni, nup);
                i += 6 + (size_t)nup * 3;
                break;
            }
            case BC_ADD: case BC_SUB: case BC_MUL: case BC_DIV: case BC_MOD: case BC_POW:
            case BC_EQ: case BC_NEQ: case BC_LT: case BC_GT: case BC_LTE: case BC_GTE:
            case BC_BAND: case BC_BOR: case BC_BXOR: case BC_SHL: case BC_SHR:
            case BC_INDEX_GET: {
                u16 a = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 b = f->code[i + 3] | (f->code[i + 4] << 8);
                u16 c = f->code[i + 5] | (f->code[i + 6] << 8);
                fprintf(out, " r%d r%d r%d", a, b, c);
                i += 7;
                break;
            }
            case BC_SET_GLOBAL: {
                u16 a = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 b = f->code[i + 3] | (f->code[i + 4] << 8);
                fprintf(out, " %d r%d", a, b);
                i += 5;
                break;
            }
            case BC_JUMP: case BC_BREAK: case BC_CONTINUE: {
                i32 off = (i32)(f->code[i + 1] | (f->code[i + 2] << 8) |
                                (f->code[i + 3] << 16) | ((u32)f->code[i + 4] << 24));
                fprintf(out, " -> %d", (int)i + off);
                i += 5;
                break;
            }
            case BC_JIF: {
                u16 a = f->code[i + 1] | (f->code[i + 2] << 8);
                i32 off = (i32)(f->code[i + 3] | (f->code[i + 4] << 8) |
                                (f->code[i + 5] << 16) | ((u32)f->code[i + 6] << 24));
                fprintf(out, " r%d -> %d", a, (int)i + off);
                i += 7;
                break;
            }
            case BC_CALL: {
                u16 d = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 fnv = f->code[i + 3] | (f->code[i + 4] << 8);
                u16 argc = f->code[i + 5] | (f->code[i + 6] << 8);
                fprintf(out, " r%d r%d (%d args)", d, fnv, argc);
                i += 7 + (size_t)argc * 2;
                break;
            }
            case BC_CALL_METHOD: {
                u16 d = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 o = f->code[i + 3] | (f->code[i + 4] << 8);
                u16 nm = f->code[i + 5] | (f->code[i + 6] << 8);
                u16 argc = f->code[i + 7] | (f->code[i + 8] << 8);
                fprintf(out, " r%d.r%s (%d args)", o, m->consts[nm].s ? m->consts[nm].s : "?", argc);
                (void)d;
                i += 9 + (size_t)argc * 2;
                break;
            }
            case BC_PROP_GET: {
                u16 d = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 o = f->code[i + 3] | (f->code[i + 4] << 8);
                u16 nm = f->code[i + 5] | (f->code[i + 6] << 8);
                fprintf(out, " r%d.%s", o, m->consts[nm].s ? m->consts[nm].s : "?");
                (void)d;
                i += 7;
                break;
            }
            case BC_NEW_ARRAY: {
                u16 d = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 argc = f->code[i + 3] | (f->code[i + 4] << 8);
                fprintf(out, " r%d (%d elems)", d, argc);
                i += 5 + (size_t)argc * 2;
                break;
            }
            case BC_NEW_MAP: {
                u16 d = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 argc = f->code[i + 3] | (f->code[i + 4] << 8);
                fprintf(out, " r%d (%d pairs)", d, argc);
                i += 5 + (size_t)argc * 4;
                break;
            }
            case BC_RANGE: {
                fprintf(out, " r%d r%d r%d inc=%d",
                        f->code[i+1] | (f->code[i+2] << 8),
                        f->code[i+3] | (f->code[i+4] << 8),
                        f->code[i+5] | (f->code[i+6] << 8), f->code[i+7]);
                i += 8;
                break;
            }
            case BC_TRY_ENTER: {
                i32 off = (i32)(f->code[i + 1] | (f->code[i + 2] << 8) |
                                (f->code[i + 3] << 16) | ((u32)f->code[i + 4] << 24));
                fprintf(out, " -> %d kind=%d err=r%d", (int)i + off, f->code[i+5],
                        f->code[i+6] | (f->code[i+7] << 8));
                i += 8;
                break;
            }
            case BC_TRY_EXIT: case BC_FINALLY_RESUME: case BC_RETHROW: {
                i += 1;
                break;
            }
            case BC_CLOSE_UPVAL: {
                u16 a = f->code[i + 1] | (f->code[i + 2] << 8);
                fprintf(out, " r%d", a);
                i += 3;
                break;
            }
            case BC_STORE_UPVAL: {
                u16 a = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 b = f->code[i + 3] | (f->code[i + 4] << 8);
                fprintf(out, " up%d r%d", a, b);
                i += 5;
                break;
            }
            case BC_CALL_SUPER: case BC_SUPER_INIT: {
                u16 d = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 nm = f->code[i + 3] | (f->code[i + 4] << 8);
                u16 argc = f->code[i + 5] | (f->code[i + 6] << 8);
                fprintf(out, " super.%s (%d args)", m->consts[nm].s ? m->consts[nm].s : "?", argc);
                (void)d;
                i += 7 + (size_t)argc * 2;
                break;
            }
            case BC_FOR_INIT: {
                fprintf(out, " r%d r%d",
                        f->code[i+1] | (f->code[i+2] << 8),
                        f->code[i+3] | (f->code[i+4] << 8));
                i += 5;
                break;
            }
            case BC_FOR_NEXT: {
                u16 it = f->code[i+1] | (f->code[i+2] << 8);
                u16 d = f->code[i+3] | (f->code[i+4] << 8);
                i32 boff = (i32)(f->code[i+5] | (f->code[i+6] << 8) | (f->code[i+7] << 16) | ((u32)f->code[i+8] << 24));
                i32 eoff = (i32)(f->code[i+9] | (f->code[i+10] << 8) | (f->code[i+11] << 16) | ((u32)f->code[i+12] << 24));
                fprintf(out, " r%d dst=r%d body=%d end=%d", it, d, (int)i + boff, (int)i + eoff);
                i += 13;
                break;
            }
            case BC_ARR_REST: {
                fprintf(out, " r%d r%d start=%d",
                        f->code[i+1] | (f->code[i+2] << 8),
                        f->code[i+3] | (f->code[i+4] << 8),
                        f->code[i+5] | (f->code[i+6] << 8));
                i += 7;
                break;
            }
            case BC_NEW_INSTANCE: case BC_NEW_STRUCT: {
                u16 d = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 c = f->code[i + 3] | (f->code[i + 4] << 8);
                u16 argc = f->code[i + 5] | (f->code[i + 6] << 8);
                fprintf(out, " r%d cls%d (%d args:", d, c, argc);
                for (int a = 0; a < argc; a++) {
                    u16 r = f->code[i + 7 + a * 2] | (f->code[i + 8 + a * 2] << 8);
                    fprintf(out, " r%d", r);
                }
                fprintf(out, ")");
                i += 7 + (size_t)argc * 2;
                break;
            }
            case BC_CLASS_DEF: {
                u16 d = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 c = f->code[i + 3] | (f->code[i + 4] << 8);
                fprintf(out, " r%d cls%d", d, c);
                i += 5;
                break;
            }
            case BC_PROP_SET: case BC_INDEX_SET: {
                u16 o = f->code[i + 1] | (f->code[i + 2] << 8);
                u16 a = f->code[i + 3] | (f->code[i + 4] << 8);
                u16 b = f->code[i + 5] | (f->code[i + 6] << 8);
                fprintf(out, " r%d %d r%d", o, a, b);
                i += 7;
                break;
            }
            default:
                fprintf(out, " (raw)");
                i += 1;
                break;
            }
            if (line) fprintf(out, "   ; line %u", line);
            fputc('\n', out);
        }
        fprintf(out, "\n");
    }
}
