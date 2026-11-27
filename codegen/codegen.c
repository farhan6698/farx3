/*
 * Farx - Code generator: lowers IR into register bytecode.
 *
 * Each IR register maps to a bytecode frame slot; symbolic labels are
 * resolved to relative jump offsets with a fixup pass.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "compiler/bytecode.h"
#include "ir/ir.h"

/* ------------------------------------------------------------------ */
/* Emitter.                                                            */
/* ------------------------------------------------------------------ */
typedef struct {
    BcModule *m;
    u8 *code;
    size_t len, cap;
    u32 *line_offsets, *line_values;
    int line_count, line_cap;
    /* label fixups */
    struct Fixup { size_t at; int label; bool is_for_next; } *fixups;
    int fixup_count, fixup_cap;
    /* label positions (per function, label ids are fn-local) */
    size_t *label_pos;
    int label_cap;
    int cur_line;
} Emitter;

static void em_init(Emitter *e, BcModule *m) {
    memset(e, 0, sizeof(Emitter));
    e->m = m;
}

static void em_free(Emitter *e) {
    free(e->fixups);
    free(e->label_pos);
    free(e->line_offsets);
    free(e->line_values);
}

static void em_byte(Emitter *e, u8 b) {
    if (e->len + 1 > e->cap) { e->cap = e->cap ? e->cap * 2 : 256; e->code = xrealloc(e->code, e->cap); }
    e->code[e->len++] = b;
}
static void em_u16(Emitter *e, u16 v) { em_byte(e, (u8)(v & 0xff)); em_byte(e, (u8)(v >> 8)); }
static void em_u32(Emitter *e, u32 v) {
    em_byte(e, (u8)(v & 0xff)); em_byte(e, (u8)((v >> 8) & 0xff));
    em_byte(e, (u8)((v >> 16) & 0xff)); em_byte(e, (u8)((v >> 24) & 0xff));
}
static void em_i32(Emitter *e, i32 v) { em_u32(e, (u32)v); }

static void em_note_line(Emitter *e, int line) {
    if (e->line_count >= e->line_cap) {
        e->line_cap = e->line_cap ? e->line_cap * 2 : 64;
        e->line_offsets = xrealloc(e->line_offsets, (size_t)e->line_cap * sizeof(u32));
        e->line_values = xrealloc(e->line_values, (size_t)e->line_cap * sizeof(u32));
    }
    e->line_offsets[e->line_count] = (u32)e->len;
    e->line_values[e->line_count] = (u32)line;
    e->line_count++;
    e->cur_line = line;
}

static void em_op(Emitter *e, BcOp op, int line) {
    em_note_line(e, line);
    em_byte(e, (u8)op);
}

static void add_fixup(Emitter *e, size_t at, int label, bool for_next) {
    if (e->fixup_count >= e->fixup_cap) {
        e->fixup_cap = e->fixup_cap ? e->fixup_cap * 2 : 16;
        e->fixups = xrealloc(e->fixups, (size_t)e->fixup_cap * sizeof(*e->fixups));
    }
    e->fixups[e->fixup_count].at = at;
    e->fixups[e->fixup_count].label = label;
    e->fixups[e->fixup_count].is_for_next = for_next;
    e->fixup_count++;
}

static void em_label_pos(Emitter *e, int label) {
    if (label >= e->label_cap) {
        int old = e->label_cap;
        e->label_cap = label + 1 < 16 ? 16 : label + 1;
        e->label_pos = xrealloc(e->label_pos, (size_t)e->label_cap * sizeof(size_t));
        for (int i = old; i < e->label_cap; i++) e->label_pos[i] = (size_t)-1;
    }
    e->label_pos[label] = e->len;
}

static size_t labels_alloc(int count) {
    size_t *p = xmalloc(sizeof(size_t) * (size_t)(count ? count : 1));
    for (int i = 0; i < count; i++) p[i] = (size_t)-1;
    return (size_t)(uintptr_t)p;
}

/* ------------------------------------------------------------------ */
/* Constants.                                                          */
/* ------------------------------------------------------------------ */
static int const_str(BcModule *m, const char *s) {
    for (int i = 0; i < m->const_count; i++)
        if (m->consts[i].kind == 0 && strcmp(m->consts[i].s, s) == 0) return i;
    m->consts = xrealloc(m->consts, sizeof(BcConst) * (size_t)(m->const_count + 1));
    m->consts[m->const_count] = (BcConst){0, 0, 0, s};
    return m->const_count++;
}
static int const_int(BcModule *m, i64 v) {
    m->consts = xrealloc(m->consts, sizeof(BcConst) * (size_t)(m->const_count + 1));
    m->consts[m->const_count] = (BcConst){1, v, 0, NULL};
    return m->const_count++;
}
static int const_float(BcModule *m, f64 v) {
    m->consts = xrealloc(m->consts, sizeof(BcConst) * (size_t)(m->const_count + 1));
    m->consts[m->const_count] = (BcConst){2, 0, v, NULL};
    return m->const_count++;
}

/* ------------------------------------------------------------------ */
/* IR -> bytecode.                                                     */
/* ------------------------------------------------------------------ */
static void cg_func(Emitter *e, IrFunc *f, BcFn *out);

static BcFn *new_bcfn(BcModule *m, const char *name, const char *file,
                      int arity, int nslots, int nup, bool is_async, bool is_method) {
    BcFn *fn = xmalloc(sizeof(BcFn));
    memset(fn, 0, sizeof(BcFn));
    fn->name = name;
    fn->file = file;
    fn->arity = arity;
    fn->nslots = nslots;
    fn->nupvals = nup;
    fn->is_async = is_async;
    fn->is_method = is_method;
    m->fns = xrealloc(m->fns, sizeof(BcFn *) * (size_t)(m->fn_count + 1));
    m->fns[m->fn_count++] = fn;
    return fn;
}

static void cg_emit_op(Emitter *e, IrOp *op) {
    switch (op->kind) {
    case IR_LABEL:
        em_label_pos(e, op->label);
        break;
    case IR_NOP:
        break;
    case IR_LOAD_CONST:
        if (op->aux == 1) { em_op(e, BC_LOAD_NIL, op->line); em_u16(e, (u16)op->dst); }
        else if (op->flag) {
            em_op(e, BC_LOAD_CONST, op->line);
            em_u16(e, (u16)op->dst);
            em_u16(e, (u16)const_float(e->m, op->fconst));
        } else if (op->sconst) {
            em_op(e, BC_LOAD_CONST, op->line);
            em_u16(e, (u16)op->dst);
            em_u16(e, (u16)const_str(e->m, op->sconst));
        } else {
            em_op(e, BC_LOAD_CONST, op->line);
            em_u16(e, (u16)op->dst);
            em_u16(e, (u16)const_int(e->m, op->iconst));
        }
        break;
    case IR_LOAD_GLOBAL:
        em_op(e, BC_LOAD_GLOBAL, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)const_str(e->m, op->name));
        break;
    case IR_SET_GLOBAL:
        em_op(e, BC_SET_GLOBAL, op->line);
        em_u16(e, (u16)const_str(e->m, op->name));
        em_u16(e, (u16)op->dst);
        break;
    case IR_MOVE:
        em_op(e, BC_MOVE, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        break;
    case IR_BINOP: {
        BcOp bc;
        switch ((TokenKind)op->aux) {
        case TK_PLUS: bc = BC_ADD; break;
        case TK_MINUS: bc = BC_SUB; break;
        case TK_STAR: bc = BC_MUL; break;
        case TK_SLASH: bc = BC_DIV; break;
        case TK_PERCENT: bc = BC_MOD; break;
        case TK_POW: bc = BC_POW; break;
        case TK_EQ: bc = BC_EQ; break;
        case TK_NEQ: bc = BC_NEQ; break;
        case TK_LT: bc = BC_LT; break;
        case TK_GT: bc = BC_GT; break;
        case TK_LTE: bc = BC_LTE; break;
        case TK_GTE: bc = BC_GTE; break;
        case TK_AMP: bc = BC_BAND; break;
        case TK_PIPE: bc = BC_BOR; break;
        case TK_CARET: bc = BC_BXOR; break;
        case TK_SHL: bc = BC_SHL; break;
        case TK_SHR: bc = BC_SHR; break;
        default: bc = BC_NOP; break;
        }
        if ((TokenKind)op->aux == TK_DOTDOT || (TokenKind)op->aux == TK_DOTDOTEQ) {
            em_op(e, BC_RANGE, op->line);
            em_u16(e, (u16)op->dst);
            em_u16(e, (u16)op->a);
            em_u16(e, (u16)op->b);
            em_byte(e, (TokenKind)op->aux == TK_DOTDOTEQ ? 1 : 0);
            break;
        }
        if (bc != BC_NOP) {
            em_op(e, bc, op->line);
            em_u16(e, (u16)op->dst);
            em_u16(e, (u16)op->a);
            em_u16(e, (u16)op->b);
        }
        break;
    }
    case IR_UNOP: {
        BcOp bc = op->aux == TK_BANG ? BC_NOT : op->aux == TK_TILDE ? BC_BITNOT : BC_NEG;
        em_op(e, bc, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        break;
    }
    case IR_LEN:
        em_op(e, BC_PROP_GET, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        em_u16(e, (u16)const_str(e->m, "len"));
        break;
    case IR_JUMP: {
        em_op(e, BC_JUMP, op->line);
        size_t at = e->len;
        em_i32(e, 0);
        add_fixup(e, at, op->label, false);
        break;
    }
    case IR_JIF:
        em_op(e, BC_JIF, op->line);
        em_u16(e, (u16)op->a);
        size_t at = e->len;
        em_i32(e, 0);
        add_fixup(e, at, op->label, false);
        break;
    case IR_CALL: {
        em_op(e, BC_CALL, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        em_u16(e, (u16)op->arg_count);
        for (int i = 0; i < op->arg_count; i++)
            em_u16(e, (u16)op->args[i]);
        break;
    }
    case IR_CALL_METHOD:
        em_op(e, BC_CALL_METHOD, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        em_u16(e, (u16)const_str(e->m, op->name));
        em_u16(e, (u16)op->arg_count);
        for (int i = 0; i < op->arg_count; i++)
            em_u16(e, (u16)op->args[i]);
        break;
    case IR_CALL_SUPER:
        em_op(e, BC_CALL_SUPER, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)const_str(e->m, op->name));
        em_u16(e, (u16)op->arg_count);
        for (int i = 0; i < op->arg_count; i++)
            em_u16(e, (u16)op->args[i]);
        break;
    case IR_SUPER_INIT:
        em_op(e, BC_SUPER_INIT, op->line);
        em_u16(e, (u16)const_str(e->m, op->name));
        em_u16(e, (u16)op->arg_count);
        for (int i = 0; i < op->arg_count; i++)
            em_u16(e, (u16)op->args[i]);
        break;
    case IR_RETURN:
        em_op(e, BC_RETURN, op->line);
        em_u16(e, (u16)op->a);
        break;
    case IR_CLOSURE: {
        IrUpval *ups;
        int nup = ir_upvals_of(op->fn, &ups);
        em_op(e, BC_CLOSURE, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->fn->id);
        em_byte(e, (u8)nup);
        for (int i = 0; i < nup; i++) {
            em_byte(e, ups[i].from_parent_slot ? 1 : 0);
            em_u16(e, (u16)ups[i].index);
        }
        break;
    }
    case IR_LOAD_UPVAL:
        em_op(e, BC_LOAD_UPVAL, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->aux);
        break;
    case IR_STORE_UPVAL:
        em_op(e, BC_STORE_UPVAL, op->line);
        em_u16(e, (u16)op->aux);
        em_u16(e, (u16)op->a);
        break;
    case IR_CLOSE_UPVAL:
        em_op(e, BC_CLOSE_UPVAL, op->line);
        em_u16(e, (u16)op->a);
        break;
    case IR_NEW_ARRAY:
        em_op(e, BC_NEW_ARRAY, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->arg_count);
        for (int i = 0; i < op->arg_count; i++)
            em_u16(e, (u16)op->args[i]);
        break;
    case IR_NEW_MAP:
        em_op(e, BC_NEW_MAP, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->arg_count);
        for (int i = 0; i < op->arg_count; i++) {
            em_u16(e, (u16)const_str(e->m, ((const char **)op->upvals)[i]));
            em_u16(e, (u16)op->args[i]);
        }
        break;
    case IR_INDEX_GET:
        em_op(e, BC_INDEX_GET, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        em_u16(e, (u16)op->b);
        break;
    case IR_INDEX_SET:
        em_op(e, BC_INDEX_SET, op->line);
        em_u16(e, (u16)op->a);
        em_u16(e, (u16)op->b);
        em_u16(e, (u16)op->dst);
        break;
    case IR_PROP_GET:
        em_op(e, BC_PROP_GET, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        em_u16(e, (u16)const_str(e->m, op->name));
        break;
    case IR_PROP_SET:
        em_op(e, BC_PROP_SET, op->line);
        em_u16(e, (u16)op->a);
        em_u16(e, (u16)const_str(e->m, op->name));
        em_u16(e, (u16)op->dst);
        break;
    case IR_NEW_INSTANCE: {
        int cls_idx = -1;
        if (op->cls) cls_idx = op->cls->bc_index;
        else if (op->st) cls_idx = op->st->bc_index;
        em_op(e, op->flag ? BC_NEW_STRUCT : BC_NEW_INSTANCE, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)cls_idx);
        em_u16(e, (u16)op->arg_count);
        for (int i = 0; i < op->arg_count; i++)
            em_u16(e, (u16)op->args[i]);
        break;
    }
    case IR_CLASS_DEF: {
        int cls_idx = op->cls ? op->cls->bc_index : (op->st ? op->st->bc_index : 0);
        em_op(e, BC_CLASS_DEF, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)cls_idx);
        break;
    }
    case IR_RANGE:
        em_op(e, BC_RANGE, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        em_u16(e, (u16)op->b);
        em_byte(e, op->flag ? 1 : 0);
        break;
    case IR_THROW:
        if (op->aux == 1) em_op(e, BC_RETHROW, op->line);
        else {
            em_op(e, BC_THROW, op->line);
            em_u16(e, (u16)op->a);
        }
        break;
    case IR_TRY_ENTER:
        em_op(e, BC_TRY_ENTER, op->line);
        size_t at2 = e->len;
        em_i32(e, 0);
        em_byte(e, (u8)op->aux);
        em_u16(e, (u16)op->dst);
        add_fixup(e, at2, op->label, false);
        break;
    case IR_TRY_EXIT:
        em_op(e, BC_TRY_EXIT, op->line);
        break;
    case IR_FINALLY_RESUME:
        em_op(e, BC_FINALLY_RESUME, op->line);
        break;
    case IR_BREAK_OP:
        em_op(e, BC_BREAK, op->line);
        size_t at3 = e->len;
        em_i32(e, 0);
        add_fixup(e, at3, op->label, false);
        break;
    case IR_CONTINUE_OP:
        em_op(e, BC_CONTINUE, op->line);
        size_t at4 = e->len;
        em_i32(e, 0);
        add_fixup(e, at4, op->label, false);
        break;
    case IR_FOR_INIT:
        em_op(e, BC_FOR_INIT, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        break;
    case IR_FOR_NEXT:
        em_op(e, BC_FOR_NEXT, op->line);
        em_u16(e, (u16)op->a);
        em_u16(e, (u16)op->dst);
        size_t at5 = e->len;
        em_i32(e, 0);
        em_i32(e, 0);
        add_fixup(e, at5, op->label, true);      /* body */
        add_fixup(e, at5 + 4, op->aux, false);   /* end */
        break;
    case IR_STR:
        em_op(e, BC_STR, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        break;
    case IR_IS:
        em_op(e, BC_IS, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        em_u16(e, (u16)const_str(e->m, op->name));
        break;
    case IR_CAST:
        em_op(e, BC_CAST, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        em_u16(e, (u16)const_str(e->m, op->name));
        break;
    case IR_IMPORT:
        em_op(e, BC_IMPORT, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)const_str(e->m, op->name));
        break;
    case IR_AWAIT:
        em_op(e, BC_AWAIT, op->line);
        em_u16(e, (u16)op->dst);
        em_u16(e, (u16)op->a);
        break;
    case IR_ASYNC_CALL: /* runtime decides; treat as a plain call */
    case IR_ARR_REST:
        if (op->kind == IR_ASYNC_CALL) {
            em_op(e, BC_CALL, op->line);
            em_u16(e, (u16)op->dst);
            em_u16(e, (u16)op->a);
            em_u16(e, (u16)op->arg_count);
            for (int i = 0; i < op->arg_count; i++)
                em_u16(e, (u16)op->args[i]);
        } else {
            em_op(e, BC_ARR_REST, op->line);
            em_u16(e, (u16)op->dst);
            em_u16(e, (u16)op->a);
            em_u16(e, (u16)op->aux);
        }
        break;
    }
}

static void cg_func(Emitter *e, IrFunc *f, BcFn *out) {
    e->len = 0;
    e->line_count = 0;
    e->fixup_count = 0;
    free(e->label_pos);
    e->label_pos = (size_t *)labels_alloc(f->label_count);
    e->label_cap = f->label_count > 0 ? f->label_count : 1;
    e->cur_line = 0;

    for (int i = 0; i < f->op_count; i++)
        cg_emit_op(e, &f->ops[i]);

    /* resolve fixups: offset = target - instruction_start */
    for (int i = 0; i < e->fixup_count; i++) {
        size_t target = e->label_pos[e->fixups[i].label];
        if (target == (size_t)-1) {
            fprintf(stderr, "farx: internal: unresolved label %d in fn '%s'\n",
                    e->fixups[i].label, out->name);
            target = e->len;
        }
        /* find instruction start: scan line table backwards */
        size_t instr_start = 0;
        for (int k = e->line_count - 1; k >= 0; k--) {
            if (e->line_offsets[k] <= e->fixups[i].at) { instr_start = e->line_offsets[k]; break; }
        }
        i32 off = (i32)(target - instr_start);
        e->code[e->fixups[i].at] = (u8)(off & 0xff);
        e->code[e->fixups[i].at + 1] = (u8)((off >> 8) & 0xff);
        e->code[e->fixups[i].at + 2] = (u8)((off >> 16) & 0xff);
        e->code[e->fixups[i].at + 3] = (u8)((off >> 24) & 0xff);
    }

    out->code = xmalloc(e->len ? e->len : 1);
    memcpy(out->code, e->code, e->len);
    out->code_len = (int)e->len;
    out->line_offsets = xmalloc(sizeof(u32) * (size_t)(e->line_count ? e->line_count : 1));
    out->line_values = xmalloc(sizeof(u32) * (size_t)(e->line_count ? e->line_count : 1));
    memcpy(out->line_offsets, e->line_offsets, sizeof(u32) * (size_t)e->line_count);
    memcpy(out->line_values, e->line_values, sizeof(u32) * (size_t)e->line_count);
    out->line_count = e->line_count;
}

BcModule *cg_compile(IrModule *ir, const char *file);

BcModule *cg_compile(IrModule *ir, const char *file) {
    BcModule *m = bc_module_new();
    m->module_name = ir->prog->module_name;
    m->file = file;

    /* classes and structs get indices first */
    for (int i = 0; i < ir->prog->count; i++) {
        Stmt *st = ir->prog->items[i];
        if (st->kind == ST_CLASS) {
            ClassDecl *c = st->as.class_s.cls;
            BcClass *bc = xmalloc(sizeof(BcClass));
            memset(bc, 0, sizeof(BcClass));
            bc->name = c->name;
            bc->super_name = c->super_name;
            bc->is_struct = false;
            bc->field_count = c->field_count;
            bc->field_names = xmalloc(sizeof(char *) * (size_t)(c->field_count ? c->field_count : 1));
            bc->field_default_fn = xmalloc(sizeof(int) * (size_t)(c->field_count ? c->field_count : 1));
            for (int k = 0; k < c->field_count; k++) {
                bc->field_names[k] = c->fields[k].name;
                bc->field_default_fn[k] = c->fields[k].default_expr ? c->fields[k].decl->index : -1;
            }
            bc->method_count = c->method_count;
            bc->method_names = xmalloc(sizeof(char *) * (size_t)(c->method_count ? c->method_count : 1));
            bc->method_fns = xmalloc(sizeof(int) * (size_t)(c->method_count ? c->method_count : 1));
            for (int k = 0; k < c->method_count; k++) {
                bc->method_names[k] = c->methods[k]->name;
                bc->method_fns[k] = c->methods[k]->body ? -1 : -1; /* patched below */
            }
            c->bc_index = m->class_count;
            bc->self_index = m->class_count;
            m->classes = xrealloc(m->classes, sizeof(BcClass *) * (size_t)(m->class_count + 1));
            m->classes[m->class_count++] = bc;
        } else if (st->kind == ST_STRUCT) {
            StructDecl *s = st->as.struct_s.st;
            BcClass *bc = xmalloc(sizeof(BcClass));
            memset(bc, 0, sizeof(BcClass));
            bc->name = s->name;
            bc->is_struct = true;
            bc->field_count = s->field_count;
            bc->field_names = xmalloc(sizeof(char *) * (size_t)(s->field_count ? s->field_count : 1));
            bc->field_default_fn = xmalloc(sizeof(int) * (size_t)(s->field_count ? s->field_count : 1));
            for (int k = 0; k < s->field_count; k++) {
                bc->field_names[k] = s->fields[k].name;
                bc->field_default_fn[k] = s->fields[k].default_expr ? s->fields[k].decl->index : -1;
            }
            s->bc_index = m->class_count;
            bc->self_index = m->class_count;
            m->classes = xrealloc(m->classes, sizeof(BcClass *) * (size_t)(m->class_count + 1));
            m->classes[m->class_count++] = bc;
        }
    }

    /* compile every function (id order matches IrFunc->id) */
    Emitter e;
    em_init(&e, m);
    for (int i = 0; i < ir->count; i++) {
        IrFunc *f = ir->funcs[i];
        BcFn *out = new_bcfn(m, f->name, file, f->nparams, f->nregs + 8, 0,
                             f->is_async, f->is_method);
        f->bc_out = out;
        cg_func(&e, f, out);
        (void)0;
    }
    /* nupvals: stored on IrFunc via upval tables */
    for (int i = 0; i < ir->count; i++) {
        IrUpval *ups;
        int nup = ir_upvals_of(ir->funcs[i], &ups);
        ((BcFn *)ir->funcs[i]->bc_out)->nupvals = nup;
    }

    /* patch class method fn indices */
    for (int i = 0; i < ir->prog->count; i++) {
        Stmt *st = ir->prog->items[i];
        if (st->kind == ST_CLASS) {
            ClassDecl *c = st->as.class_s.cls;
            BcClass *bc = m->classes[c->bc_index];
            for (int k = 0; k < c->method_count; k++) {
                /* find the IrFunc for this method: search by src pointer */
                for (int fi = 0; fi < ir->count; fi++) {
                    if (ir->funcs[fi]->src == c->methods[k]) {
                        bc->method_fns[k] = fi;
                        break;
                    }
                }
            }
        }
    }
    em_free(&e);
    return m;
}
