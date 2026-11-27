/*
 * Farx - AST constructors and debug dumper.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "ast.h"

void ast_dump_stmt(const Stmt *s, FILE *out, int ind);

Expr *ast_expr(ExprKind kind, int line, int col, Arena *a) {
    Expr *e = arena_alloc(a, sizeof(Expr));
    memset(e, 0, sizeof(Expr));
    e->kind = kind;
    e->line = line;
    e->col = col;
    return e;
}

Stmt *ast_stmt(StmtKind kind, int line, int col, Arena *a) {
    Stmt *s = arena_alloc(a, sizeof(Stmt));
    memset(s, 0, sizeof(Stmt));
    s->kind = kind;
    s->line = line;
    s->col = col;
    return s;
}

TypeExpr *ast_type_named(const char *name, int line, Arena *a) {
    TypeExpr *t = arena_alloc(a, sizeof(TypeExpr));
    memset(t, 0, sizeof(TypeExpr));
    t->kind = TX_NAMED;
    t->name = name;
    t->line = line;
    return t;
}

TypeExpr *ast_type_fn(TypeExpr **params, int nparams, TypeExpr *ret, int line, Arena *a) {
    TypeExpr *t = arena_alloc(a, sizeof(TypeExpr));
    memset(t, 0, sizeof(TypeExpr));
    t->kind = TX_FN;
    t->params = params;
    t->param_count = nparams;
    t->ret = ret;
    t->line = line;
    return t;
}

Pattern *ast_pattern(int kind, int line, Arena *a) {
    Pattern *p = arena_alloc(a, sizeof(Pattern));
    memset(p, 0, sizeof(Pattern));
    p->kind = kind;
    p->line = line;
    return p;
}

Param *ast_param(const char *name, TypeExpr *typ, Arena *a) {
    Param *p = arena_alloc(a, sizeof(Param));
    memset(p, 0, sizeof(Param));
    p->name = name;
    p->typ = typ;
    return p;
}

FieldDecl *ast_field(bool is_const, const char *name, TypeExpr *typ, Expr *def, int line, Arena *a) {
    FieldDecl *f = arena_alloc(a, sizeof(FieldDecl));
    memset(f, 0, sizeof(FieldDecl));
    f->is_const = is_const;
    f->name = name;
    f->typ = typ;
    f->default_expr = def;
    f->line = line;
    return f;
}

FnDecl *ast_fndecl(const char *name, int line, Arena *a) {
    FnDecl *f = arena_alloc(a, sizeof(FnDecl));
    memset(f, 0, sizeof(FnDecl));
    f->name = name;
    f->line = line;
    return f;
}

ClassDecl *ast_classdecl(const char *name, int line, Arena *a) {
    ClassDecl *c = arena_alloc(a, sizeof(ClassDecl));
    memset(c, 0, sizeof(ClassDecl));
    c->name = name;
    c->line = line;
    return c;
}

StructDecl *ast_structdecl(const char *name, int line, Arena *a) {
    StructDecl *s = arena_alloc(a, sizeof(StructDecl));
    memset(s, 0, sizeof(StructDecl));
    s->name = name;
    s->line = line;
    return s;
}

CatchClause *ast_catch(const char *var, TypeExpr *typ, int line, Arena *a) {
    CatchClause *c = arena_alloc(a, sizeof(CatchClause));
    memset(c, 0, sizeof(CatchClause));
    c->var = var;
    c->typ = typ;
    c->line = line;
    return c;
}

MatchArm *ast_match_arm(int line, Arena *a) {
    MatchArm *m = arena_alloc(a, sizeof(MatchArm));
    memset(m, 0, sizeof(MatchArm));
    m->line = line;
    return m;
}

/* ------------------------------------------------------------------ */
/* Debug dumper.                                                       */
/* ------------------------------------------------------------------ */
const char *ast_expr_kind_name(ExprKind k) {
    switch (k) {
    case EX_INT: return "Int";
    case EX_FLOAT: return "Float";
    case EX_STRING: return "String";
    case EX_INTERP: return "Interp";
    case EX_BOOL: return "Bool";
    case EX_NIL: return "Nil";
    case EX_IDENT: return "Ident";
    case EX_BINARY: return "Binary";
    case EX_UNARY: return "Unary";
    case EX_LOGICAL: return "Logical";
    case EX_ASSIGN: return "Assign";
    case EX_INDEX: return "Index";
    case EX_MEMBER: return "Member";
    case EX_CALL: return "Call";
    case EX_NEW: return "New";
    case EX_ARRAY: return "Array";
    case EX_MAP: return "Map";
    case EX_RANGE: return "Range";
    case EX_LAMBDA: return "Lambda";
    case EX_IF: return "IfExpr";
    case EX_MATCH: return "Match";
    case EX_IS: return "Is";
    case EX_AS: return "As";
    case EX_SELF: return "Self";
    case EX_SUPER: return "Super";
    case EX_AWAIT: return "Await";
    case EX_BLOCK: return "Block";
    }
    return "?";
}

const char *ast_stmt_kind_name(StmtKind k) {
    switch (k) {
    case ST_LET: return "Let";
    case ST_EXPR: return "Expr";
    case ST_BLOCK: return "Block";
    case ST_IF: return "If";
    case ST_WHILE: return "While";
    case ST_LOOP: return "Loop";
    case ST_FOR: return "For";
    case ST_BREAK: return "Break";
    case ST_CONTINUE: return "Continue";
    case ST_RETURN: return "Return";
    case ST_THROW: return "Throw";
    case ST_TRY: return "Try";
    case ST_FN: return "Fn";
    case ST_CLASS: return "Class";
    case ST_STRUCT: return "Struct";
    case ST_IMPORT: return "Import";
    case ST_EMPTY: return "Empty";
    }
    return "?";
}

static void indent(FILE *out, int n) {
    for (int i = 0; i < n; i++) fputs("  ", out);
}

static void dump_typeexpr(const TypeExpr *t, FILE *out) {
    if (!t) { fputs("<none>", out); return; }
    if (t->kind == TX_FN) {
        fputs("Fn(", out);
        for (int i = 0; i < t->param_count; i++) {
            if (i) fputs(", ", out);
            dump_typeexpr(t->params[i], out);
        }
        fputs(") -> ", out);
        dump_typeexpr(t->ret, out);
        return;
    }
    fputs(t->name, out);
    if (t->gen_count > 0) {
        fputs("<", out);
        for (int i = 0; i < t->gen_count; i++) {
            if (i) fputs(", ", out);
            dump_typeexpr(t->gen[i], out);
        }
        fputs(">", out);
    }
}

static void dump_pattern(const Pattern *p, FILE *out) {
    switch (p->kind) {
    case PT_LITERAL: ast_dump_expr(p->literal, out, 0); break;
    case PT_WILDCARD: fputs("_", out); break;
    case PT_BINDING: fputs(p->bind, out); break;
    case PT_TYPE: fputs("is ", out); dump_typeexpr(p->typ, out); break;
    case PT_ARRAY:
        fputs("[", out);
        for (int i = 0; i < p->elem_count; i++) {
            if (i) fputs(", ", out);
            dump_pattern(p->elems[i], out);
        }
        if (p->has_rest) fputs(p->rest_bind ? p->rest_bind : "_", out), fputs("..", out);
        fputs("]", out);
        break;
    }
}

void ast_dump_expr(const Expr *e, FILE *out, int ind) {
    if (!e) return;
    indent(out, ind);
    switch (e->kind) {
    case EX_INT: fprintf(out, "%lld\n", (long long)e->as.int_lit.v); break;
    case EX_FLOAT: fprintf(out, "%g\n", e->as.float_lit.v); break;
    case EX_STRING: {
        int n = e->as.str_lit.len;
        fprintf(out, "\"%.*s\"\n", n, e->as.str_lit.raw);
        break;
    }
    case EX_INTERP:
        fprintf(out, "(Interp\n");
        for (int i = 0; i < e->as.interp.count; i++) ast_dump_expr(e->as.interp.parts[i], out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_BOOL: fprintf(out, "%s\n", e->as.bool_lit.v ? "true" : "false"); break;
    case EX_NIL: fputs("nil\n", out); break;
    case EX_IDENT: fprintf(out, "%s\n", e->as.ident.name); break;
    case EX_BINARY:
        fprintf(out, "(Binary %s\n", lx_token_name(e->as.bin.op));
        ast_dump_expr(e->as.bin.l, out, ind + 1);
        ast_dump_expr(e->as.bin.r, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_LOGICAL:
        fprintf(out, "(Logical %s\n", lx_token_name(e->as.logic.op));
        ast_dump_expr(e->as.logic.l, out, ind + 1);
        ast_dump_expr(e->as.logic.r, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_UNARY:
        fprintf(out, "(Unary %s\n", lx_token_name(e->as.un.op));
        ast_dump_expr(e->as.un.e, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_ASSIGN:
        fprintf(out, "(Assign %s\n", lx_token_name(e->as.assign.op));
        ast_dump_expr(e->as.assign.target, out, ind + 1);
        ast_dump_expr(e->as.assign.value, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_INDEX:
        fputs("(Index\n", out);
        ast_dump_expr(e->as.index.obj, out, ind + 1);
        ast_dump_expr(e->as.index.idx, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_MEMBER:
        fprintf(out, "(Member .%s\n", e->as.member.name);
        ast_dump_expr(e->as.member.obj, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_CALL:
        fputs("(Call\n", out);
        ast_dump_expr(e->as.call.callee, out, ind + 1);
        for (int i = 0; i < e->as.call.arg_count; i++) ast_dump_expr(e->as.call.args[i], out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_NEW:
        fprintf(out, "(New %s\n", e->as.new.name);
        for (int i = 0; i < e->as.new.arg_count; i++) ast_dump_expr(e->as.new.args[i], out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_ARRAY:
        fputs("[\n", out);
        for (int i = 0; i < e->as.array.count; i++) ast_dump_expr(e->as.array.elems[i], out, ind + 1);
        indent(out, ind); fputs("]\n", out);
        break;
    case EX_MAP:
        fputs("{\n", out);
        for (int i = 0; i < e->as.map.count; i++) {
            indent(out, ind + 1);
            fprintf(out, "%s: \n", e->as.map.pairs[i].key);
            ast_dump_expr(e->as.map.pairs[i].val, out, ind + 2);
        }
        indent(out, ind); fputs("}\n", out);
        break;
    case EX_RANGE:
        fputs("(Range\n", out);
        ast_dump_expr(e->as.range.lo, out, ind + 1);
        ast_dump_expr(e->as.range.hi, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_LAMBDA:
        fputs("(Lambda (", out);
        for (int i = 0; i < e->as.lambda.param_count; i++)
            fprintf(out, "%s%s", i ? " " : "", e->as.lambda.params[i].name);
        fputs(")\n", out);
        ast_dump_expr(e->as.lambda.body, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_IF:
        fputs("(IfExpr\n", out);
        ast_dump_expr(e->as.if_expr.cond, out, ind + 1);
        indent(out, ind + 1); fputs("then:\n", out);
        ast_dump_stmt(e->as.if_expr.then_b, out, ind + 2);
        if (e->as.if_expr.else_b) {
            indent(out, ind + 1); fputs("else:\n", out);
            ast_dump_stmt(e->as.if_expr.else_b, out, ind + 2);
        }
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_MATCH:
        fputs("(Match\n", out);
        ast_dump_expr(e->as.match.subject, out, ind + 1);
        for (int i = 0; i < e->as.match.arm_count; i++) {
            MatchArm *arm = &e->as.match.arms[i];
            indent(out, ind + 1);
            fputs("arm ", out);
            for (int j = 0; j < arm->pattern_count; j++) {
                if (j) fputs(" | ", out);
                dump_pattern(arm->patterns[j], out);
            }
            if (arm->guard) {
                fputs(" if\n", out);
                ast_dump_expr(arm->guard, out, ind + 2);
            }
            fputs(" =>\n", out);
            ast_dump_expr(arm->body, out, ind + 2);
        }
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_IS:
        fputs("(Is ", out);
        dump_typeexpr(e->as.is.typ, out);
        fputs("\n", out);
        ast_dump_expr(e->as.is.e, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_AS:
        fputs("(As ", out);
        dump_typeexpr(e->as.as.typ, out);
        fputs("\n", out);
        ast_dump_expr(e->as.as.e, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case EX_SELF: fputs("self\n", out); break;
    case EX_SUPER: fprintf(out, "(Super %s)\n", e->as.super.name); break;
    case EX_AWAIT: fputs("(Await\n", out); ast_dump_expr(e->as.await.e, out, ind + 1); indent(out, ind); fputs(")\n", out); break;
    case EX_BLOCK:
        fputs("(Block\n", out);
        for (Stmt **s = e->as.block.stmts, **end = s + e->as.block.count; s < end; s++)
            ast_dump_stmt(*s, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    }
}

static void dump_fn_decl(const FnDecl *f, FILE *out, int ind) {
    indent(out, ind);
    fprintf(out, "(Fn %s%s(", f->is_async ? "async " : "", f->name);
    for (int i = 0; i < f->param_count; i++) {
        if (i) fputs(", ", out);
        fprintf(out, "%s: ", f->params[i].name);
        dump_typeexpr(f->params[i].typ, out);
    }
    fputs(")", out);
    if (f->ret) { fputs(" -> ", out); dump_typeexpr(f->ret, out); }
    fputs("\n", out);
    ast_dump_stmt(f->body, out, ind + 1);
    indent(out, ind); fputs(")\n", out);
}

void ast_dump_stmt(const Stmt *s, FILE *out, int ind) {
    if (!s) return;
    indent(out, ind);
    switch (s->kind) {
    case ST_LET:
        fprintf(out, "(Let %s%s: ", s->as.let.is_const ? "const " : "", s->as.let.name);
        dump_typeexpr(s->as.let.typ, out);
        fputs("\n", out);
        ast_dump_expr(s->as.let.init, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case ST_EXPR: ast_dump_expr(s->as.expr.e, out, ind); break;
    case ST_BLOCK:
        fputs("(Block\n", out);
        for (int i = 0; i < s->as.block.count; i++) ast_dump_stmt(s->as.block.stmts[i], out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case ST_IF:
        fputs("(If\n", out);
        ast_dump_expr(s->as.if_s.cond, out, ind + 1);
        ast_dump_stmt(s->as.if_s.then_b, out, ind + 1);
        if (s->as.if_s.else_b) {
            indent(out, ind + 1); fputs("else:\n", out);
            ast_dump_stmt(s->as.if_s.else_b, out, ind + 1);
        }
        indent(out, ind); fputs(")\n", out);
        break;
    case ST_WHILE:
        fputs("(While\n", out);
        ast_dump_expr(s->as.while_s.cond, out, ind + 1);
        ast_dump_stmt(s->as.while_s.body, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case ST_LOOP: fputs("(Loop\n", out); ast_dump_stmt(s->as.loop_s.body, out, ind + 1); indent(out, ind); fputs(")\n", out); break;
    case ST_FOR:
        fprintf(out, "(For %s in\n", s->as.for_s.var);
        ast_dump_expr(s->as.for_s.iter, out, ind + 1);
        ast_dump_stmt(s->as.for_s.body, out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    case ST_BREAK: fputs("break\n", out); break;
    case ST_CONTINUE: fputs("continue\n", out); break;
    case ST_RETURN:
        fputs("(Return", out);
        if (s->as.return_s.e) { fputs("\n", out); ast_dump_expr(s->as.return_s.e, out, ind + 1); }
        fputs(")\n", out);
        break;
    case ST_THROW: fputs("(Throw\n", out); ast_dump_expr(s->as.throw_s.e, out, ind + 1); indent(out, ind); fputs(")\n", out); break;
    case ST_TRY:
        fputs("(Try\n", out);
        ast_dump_stmt(s->as.try_s.body, out, ind + 1);
        for (int i = 0; i < s->as.try_s.catch_count; i++) {
            CatchClause *c = &s->as.try_s.catches[i];
            indent(out, ind + 1);
            fprintf(out, "catch %s: ", c->var ? c->var : "_");
            dump_typeexpr(c->typ, out);
            fputs("\n", out);
            ast_dump_stmt(c->block, out, ind + 2);
        }
        if (s->as.try_s.finally_b) {
            indent(out, ind + 1); fputs("finally:\n", out);
            ast_dump_stmt(s->as.try_s.finally_b, out, ind + 2);
        }
        indent(out, ind); fputs(")\n", out);
        break;
    case ST_FN: dump_fn_decl(s->as.fn_s.fn, out, ind); break;
    case ST_CLASS: {
        ClassDecl *c = s->as.class_s.cls;
        indent(out, ind);
        fprintf(out, "(Class %s", c->name);
        if (c->super_name) fprintf(out, " extends %s", c->super_name);
        fputs("\n", out);
        for (int i = 0; i < c->field_count; i++) {
            indent(out, ind + 1);
            fprintf(out, "(Field %s: ", c->fields[i].name);
            dump_typeexpr(c->fields[i].typ, out);
            fputs(")\n", out);
        }
        for (int i = 0; i < c->method_count; i++) dump_fn_decl(c->methods[i], out, ind + 1);
        indent(out, ind); fputs(")\n", out);
        break;
    }
    case ST_STRUCT: {
        StructDecl *st = s->as.struct_s.st;
        indent(out, ind);
        fprintf(out, "(Struct %s\n", st->name);
        for (int i = 0; i < st->field_count; i++) {
            indent(out, ind + 1);
            fprintf(out, "(Field %s: ", st->fields[i].name);
            dump_typeexpr(st->fields[i].typ, out);
            fputs(")\n", out);
        }
        indent(out, ind); fputs(")\n", out);
        break;
    }
    case ST_IMPORT:
        if (s->as.import.from_style) {
            fprintf(out, "(From %s import ", s->as.import.module);
            for (int i = 0; i < s->as.import.name_count; i++) fprintf(out, "%s%s", s->as.import.names[i], i + 1 < s->as.import.name_count ? ", " : "");
            fputs(")\n", out);
        } else {
            fprintf(out, "(Import %s)\n", s->as.import.module);
        }
        break;
    case ST_EMPTY: fputs(";\n", out); break;
    }
}

void ast_dump(const Program *p, FILE *out) {
    fprintf(out, "(Program %s\n", p->module_name);
    for (int i = 0; i < p->count; i++) ast_dump_stmt(p->items[i], out, 1);
    fputs(")\n", out);
}
