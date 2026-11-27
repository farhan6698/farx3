/*
 * Farx Programming Language - Common definitions and utilities.
 *
 * This header is shared by every stage of the compiler pipeline
 * (lexer -> parser -> AST -> semantic -> IR -> codegen) and by the
 * runtime (VM, scheduler, natives).
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_H
#define FARX_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FARX_VERSION "1.0.0"
#define FARX_BC_MAGIC "FARXBC01" /* bytecode file magic (8 bytes) */

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t  i32;
typedef int64_t  i64;
typedef uint64_t u64;
typedef double   f64;

/* ------------------------------------------------------------------ */
/* Memory helpers: the whole toolchain aborts on OOM.                  */
/* ------------------------------------------------------------------ */
static inline void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) { fprintf(stderr, "farx: fatal: out of memory\n"); exit(70); }
    return p;
}
static inline void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) { fprintf(stderr, "farx: fatal: out of memory\n"); exit(70); }
    return q;
}
static inline void *xcalloc(size_t n, size_t sz) {
    void *p = calloc(n ? n : 1, sz ? sz : 1);
    if (!p) { fprintf(stderr, "farx: fatal: out of memory\n"); exit(70); }
    return p;
}
static inline char *xstrdup(const char *s) {
    char *p = xmalloc(strlen(s) + 1);
    strcpy(p, s);
    return p;
}

/* ------------------------------------------------------------------ */
/* Generic dynamic arrays.                                             */
/* ------------------------------------------------------------------ */
static inline void da_grow(void **items, int *len, int *cap, size_t esz) {
    if (*len < *cap) return;
    *cap = *cap ? *cap * 2 : 8;
    *items = xrealloc(*items, (size_t)(*cap) * esz);
}
#define DA(name, T)  typedef struct { T *items; int len; int cap; } name;
#define da_push(a, v) (da_grow((void **)&(a)->items, &(a)->len, &(a)->cap, sizeof(*(a)->items)), \
                       (a)->items[(a)->len++] = (v))
#define da_pop(a)    ((a)->items[--(a)->len])
#define da_top(a)    ((a)->items[(a)->len - 1])
#define da_free(a)   (free((a)->items), (a)->items = NULL, (a)->len = (a)->cap = 0)

/* ------------------------------------------------------------------ */
/* Arena allocator: all compiler-phase memory lives here and is freed  */
/* in one shot when the compilation finishes.                          */
/* ------------------------------------------------------------------ */
typedef struct ArenaChunk {
    struct ArenaChunk *next;
    size_t used, cap;
    char *data;
} ArenaChunk;

typedef struct Arena { ArenaChunk *head; size_t total; } Arena;

static inline void arena_init(Arena *a) { a->head = NULL; a->total = 0; }
static inline void *arena_alloc(Arena *a, size_t n) {
    n = (n + 15u) & ~(size_t)15u; /* 16-byte alignment */
    if (!a->head || a->head->used + n > a->head->cap) {
        ArenaChunk *c = xmalloc(sizeof(ArenaChunk));
        c->cap = n > (64u * 1024u) ? n : (64u * 1024u);
        c->data = xmalloc(c->cap);
        c->used = 0;
        c->next = a->head;
        a->head = c;
        a->total += c->cap;
    }
    void *p = a->head->data + a->head->used;
    a->head->used += n;
    return p;
}
static inline char *arena_strndup(Arena *a, const char *s, size_t n) {
    char *p = arena_alloc(a, n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}
static inline char *arena_strdup(Arena *a, const char *s) {
    return arena_strndup(a, s, strlen(s));
}
static inline void arena_free(Arena *a) {
    ArenaChunk *c = a->head;
    while (c) { ArenaChunk *n = c->next; free(c->data); free(c); c = n; }
    a->head = NULL; a->total = 0;
}

/* ------------------------------------------------------------------ */
/* StrBuf: growable string builder used everywhere.                    */
/* ------------------------------------------------------------------ */
typedef struct { char *data; size_t len, cap; } StrBuf;

static inline void sb_init(StrBuf *sb) { sb->data = NULL; sb->len = 0; sb->cap = 0; }
static inline void sb_reserve(StrBuf *sb, size_t extra) {
    if (sb->len + extra + 1 > sb->cap) {
        sb->cap = (sb->len + extra + 1) * 2;
        sb->data = xrealloc(sb->data, sb->cap);
    }
}
static inline void sb_append_n(StrBuf *sb, const char *s, size_t n) {
    sb_reserve(sb, n);
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = 0;
}
static inline void sb_append(StrBuf *sb, const char *s) { sb_append_n(sb, s, strlen(s)); }
static inline void sb_putc(StrBuf *sb, char c) { sb_append_n(sb, &c, 1); }

static inline void sb_vprintf(StrBuf *sb, const char *fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    int need = vsnprintf(NULL, 0, fmt, ap);
    if (need < 0) return;
    sb_reserve(sb, (size_t)need);
    vsnprintf(sb->data + sb->len, (size_t)need + 1, fmt, ap2);
    sb->len += (size_t)need;
    va_end(ap2);
}
static inline void sb_printf(StrBuf *sb, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); sb_vprintf(sb, fmt, ap); va_end(ap);
}
static inline char *sb_drain(Arena *a, StrBuf *sb) {
    char *p = arena_strndup(a, sb->data ? sb->data : "", sb->len);
    free(sb->data); sb->data = NULL; sb->len = sb->cap = 0;
    return p;
}
static inline void sb_free(StrBuf *sb) { free(sb->data); sb->data = NULL; sb->len = sb->cap = 0; }

/* ------------------------------------------------------------------ */
/* Diagnostic collection shared by all front-end stages.               */
/* ------------------------------------------------------------------ */
typedef struct {
    const char *file;
    int line, col;
    char *msg;
} FarxError;

DA(Errors, FarxError)

static inline void err_add(Errors *errs, const char *file, int line, int col, const char *fmt, ...) {
    FarxError e;
    e.file = file; e.line = line; e.col = col;
    va_list ap; va_start(ap, fmt);
    StrBuf sb; sb_init(&sb); sb_vprintf(&sb, fmt, ap); va_end(ap);
    e.msg = xstrdup(sb.data ? sb.data : "");
    sb_free(&sb);
    da_push(errs, e);
}
static inline void errors_print(const Errors *errs) {
    for (int i = 0; i < errs->len; i++) {
        const FarxError *e = &errs->items[i];
        fprintf(stderr, "%s:%d:%d: error: %s\n", e->file ? e->file : "<input>", e->line, e->col, e->msg);
    }
}
static inline void errors_free(Errors *errs) {
    for (int i = 0; i < errs->len; i++) free(errs->items[i].msg);
    da_free(errs);
}

/* ------------------------------------------------------------------ */
/* Small file utilities.                                               */
/* ------------------------------------------------------------------ */
static inline char *read_file_or_null(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return NULL; }
    char *buf = xmalloc((size_t)n + 1);
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    if (out_len) *out_len = got;
    return buf;
}
static inline bool write_file_atomic(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, len, f) == len;
    fclose(f);
    return ok;
}

#endif /* FARX_H */
