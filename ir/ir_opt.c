/*
 * Farx - IR optimizer: constant folding and jump threading.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "ir.h"

/* Where do labels point? op index of each label id. */
static int *label_pos(IrFunc *f) {
    int *pos = xmalloc(sizeof(int) * (size_t)(f->label_count ? f->label_count : 1));
    for (int i = 0; i < f->label_count; i++) pos[i] = -1;
    for (int i = 0; i < f->op_count; i++)
        if (f->ops[i].kind == IR_LABEL) pos[f->ops[i].label] = i;
    return pos;
}

static bool fold_binop(TokenKind op, IrOp *a, IrOp *b, IrOp *out) {
    if (a->kind != IR_LOAD_CONST || b->kind != IR_LOAD_CONST) return false;
    out->kind = IR_LOAD_CONST;
    out->flag = false;
    out->aux = 0;
    bool af = a->flag, bf = b->flag; /* float consts */
    if (op == TK_PLUS && !af && !bf) { out->iconst = a->iconst + b->iconst; return true; }
    if ((op == TK_PLUS || op == TK_MINUS || op == TK_STAR || op == TK_SLASH) && (af || bf)) {
        f64 x = af ? a->fconst : (f64)a->iconst;
        f64 y = bf ? b->fconst : (f64)b->iconst;
        f64 r = op == TK_PLUS ? x + y : op == TK_MINUS ? x - y : op == TK_STAR ? x * y :
                (y != 0 ? x / y : 0);
        out->flag = true;
        out->fconst = r;
        return true;
    }
    if (!af && !bf) {
        switch (op) {
        case TK_MINUS: out->iconst = a->iconst - b->iconst; return true;
        case TK_STAR: out->iconst = a->iconst * b->iconst; return true;
        case TK_SLASH: if (b->iconst != 0) { out->iconst = a->iconst / b->iconst; return true; } return false;
        case TK_PERCENT: if (b->iconst != 0) { out->iconst = a->iconst % b->iconst; return true; } return false;
        case TK_EQ: out->iconst = a->iconst == b->iconst ? 1 : 0; return true;
        case TK_NEQ: out->iconst = a->iconst != b->iconst ? 1 : 0; return true;
        case TK_LT: out->iconst = a->iconst < b->iconst ? 1 : 0; return true;
        case TK_GT: out->iconst = a->iconst > b->iconst ? 1 : 0; return true;
        case TK_LTE: out->iconst = a->iconst <= b->iconst ? 1 : 0; return true;
        case TK_GTE: out->iconst = a->iconst >= b->iconst ? 1 : 0; return true;
        case TK_SHL: out->iconst = a->iconst << b->iconst; return true;
        case TK_SHR: out->iconst = a->iconst >> b->iconst; return true;
        case TK_AMP: out->iconst = a->iconst & b->iconst; return true;
        case TK_PIPE: out->iconst = a->iconst | b->iconst; return true;
        case TK_CARET: out->iconst = a->iconst ^ b->iconst; return true;
        default: return false;
        }
    }
    if (op == TK_EQ || op == TK_NEQ) {
        bool eq = af == bf && (af ? a->fconst == b->fconst : a->iconst == b->iconst);
        out->iconst = (op == TK_EQ) == eq ? 1 : 0;
        return true;
    }
    return false;
}

static void fold_constants(IrFunc *f) {
    for (int i = 0; i + 2 < f->op_count; i++) {
        if (f->ops[i + 2].kind == IR_BINOP &&
            f->ops[i].kind == IR_LOAD_CONST && f->ops[i + 1].kind == IR_LOAD_CONST &&
            f->ops[i].dst == f->ops[i + 2].a && f->ops[i + 1].dst == f->ops[i + 2].b) {
            IrOp folded;
            memset(&folded, 0, sizeof(folded));
            if (fold_binop((TokenKind)f->ops[i + 2].aux, &f->ops[i], &f->ops[i + 1], &folded)) {
                folded.dst = f->ops[i + 2].dst;
                folded.line = f->ops[i + 2].line;
                f->ops[i] = folded;
                f->ops[i + 1].kind = IR_NOP;
                f->ops[i + 2].kind = IR_NOP;
                i += 2;
            }
        }
    }
}

static void thread_jumps(IrFunc *f) {
    int *pos = label_pos(f);
    for (int iter = 0; iter < 10; iter++) {
        bool changed = false;
        for (int i = 0; i < f->op_count; i++) {
            IrOp *op = &f->ops[i];
            if (op->kind == IR_JUMP || op->kind == IR_JIF || op->kind == IR_BREAK_OP ||
                op->kind == IR_CONTINUE_OP || op->kind == IR_FOR_NEXT) {
                int target = pos[op->label];
                if (target >= 0 && target + 1 < f->op_count &&
                    f->ops[target + 1].kind == IR_JUMP) {
                    int new_target = pos[f->ops[target + 1].label];
                    if (new_target >= 0 && new_target != op->label) {
                        op->label = f->ops[target + 1].label;
                        changed = true;
                    }
                }
            }
        }
        if (!changed) break;
    }
    free(pos);
}

static void remove_nops(IrFunc *f) {
    int w = 0;
    for (int i = 0; i < f->op_count; i++)
        if (f->ops[i].kind != IR_NOP) f->ops[w++] = f->ops[i];
    f->op_count = w;
}

void ir_optimize(IrModule *m, Arena *a) {
    (void)a;
    for (int i = 0; i < m->count; i++) {
        IrFunc *f = m->funcs[i];
        fold_constants(f);
        remove_nops(f);
        thread_jumps(f);
    }
}
