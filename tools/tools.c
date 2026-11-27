/*
 * Farx - Developer tools: REPL, formatter, linter and package manager.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#define _POSIX_C_SOURCE 200809L
#include "farx.h"
#include "lexer/lexer.h"
#include "parser/parser.h"
#include "ast/ast.h"
#include "semantic/sema.h"
#include "compiler/pipeline.h"
#include "runtime/vm.h"
#include <stdlib.h>
#include <math.h>
#include <unistd.h>
#include <sys/stat.h>

Value vm_run_sync(VM *vm, Value fnval, Value *args, int argc);
void pipeline_add_search_path(const char *path);

/* ================================================================== */
/* REPL                                                               */
/* ================================================================== */
static bool braces_balanced(const char *src) {
    int depth = 0;
    bool in_str = false, in_char = false;
    for (const char *p = src; *p; p++) {
        char c = *p;
        if (in_str) { if (c == '\\' && p[1]) p++; else if (c == '"') in_str = false; continue; }
        if (c == '"') { in_str = true; continue; }
        (void)in_char;
        if (c == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
        if (c == '{') depth++;
        else if (c == '}') depth--;
    }
    return depth <= 0 && !in_str;
}

int farx_repl(void) {
    printf("Farx %s — interactive REPL\n", FARX_VERSION);
    printf("Type .help for help, .exit to quit.\n\n");

    VM *vm = pipeline_create_vm();
    StrBuf acc;
    sb_init(&acc);
    char *line = NULL;
    size_t line_cap = 0;
    bool interactive = isatty(0);

    for (;;) {
        if (interactive) fputs(acc.len > 0 ? "... " : ">>> ", stdout);
        ssize_t n = getline(&line, &line_cap, stdin);
        if (n < 0) { printf("\n"); break; }
        if (line[0] == '.' && acc.len == 0) {
            if (strncmp(line, ".exit", 5) == 0) break;
            if (strncmp(line, ".help", 5) == 0) {
                printf(".exit   quit the REPL\n");
                printf(".reset  clear the current buffer\n");
                printf("Everything else is compiled and run as Farx code.\n");
                continue;
            }
            if (strncmp(line, ".reset", 6) == 0) { acc.len = 0; if (acc.data) acc.data[0] = 0; continue; }
            printf("unknown command (try .help)\n");
            continue;
        }
        sb_append(&acc, line);
        if (!braces_balanced(acc.data)) continue;

        /* compile + run as module */
        Errors errs;
        memset(&errs, 0, sizeof(errs));
        Arena a;
        arena_init(&a);
        char vpath[64];
        snprintf(vpath, sizeof(vpath), "<repl%d>", (int)(acc.len % 1000));
        BcModule *m = pipeline_compile_source(acc.data, NULL, vpath,
                                              (CompileOptions){false, false, false, false, false, false},
                                              &a, &errs);
        if (!m || errs.len) {
            errors_print(&errs);
        } else {
            /* run synchronously via a fresh module instance */
            ObjModule *mod = vm_new_module(vm, vpath);
            mod->bc = m;
            vm_register_module(vm, mod);
            extern void natives_install_builtins(VM *vm, ObjModule *mod);
            natives_install_builtins(vm, mod);
            Value fnv = val_obj((Obj *)vm_new_fn(vm, m->fns[0], mod));
            Value r = vm_run_sync(vm, fnv, NULL, 0);
            if (vm->native_throw_flag) {
                vm->native_throw_flag = false;
                char *msg = val_to_string(vm, vm->native_thrown);
                printf("error: %s\n", msg);
                free(msg);
            } else {
                /* echo the value of trailing expression statements */
                bool printed = false;
                for (int i = m->fn_count - 1; i >= 0 && !printed; i--) {}
                (void)printed;
                if (r.kind != VAL_NIL) {
                    char *s = val_to_string(vm, r);
                    printf("= %s\n", s);
                    free(s);
                }
            }
        }
        errors_free(&errs);
        arena_free(&a);
        acc.len = 0;
        if (acc.data) acc.data[0] = 0;
        fflush(stdout);
    }
    free(line);
    sb_free(&acc);
    return 0;
}

/* ================================================================== */
/* Formatter                                                          */
/* ================================================================== */
typedef struct { FILE *out; int indent; } Printer;

static void pf_indent(Printer *p) {
    for (int i = 0; i < p->indent; i++) fputs("  ", p->out);
}

static void pf_stmt(Printer *p, const Stmt *s);

static const char *op_symbol(TokenKind k) {
    switch (k) {
    case TK_PLUS: return "+";
    case TK_MINUS: return "-";
    case TK_STAR: return "*";
    case TK_SLASH: return "/";
    case TK_PERCENT: return "%";
    case TK_POW: return "**";
    case TK_EQ: return "==";
    case TK_NEQ: return "!=";
    case TK_LT: return "<";
    case TK_GT: return ">";
    case TK_LTE: return "<=";
    case TK_GTE: return ">=";
    case TK_AMP: return "&";
    case TK_PIPE: return "|";
    case TK_CARET: return "^";
    case TK_SHL: return "<<";
    case TK_SHR: return ">>";
    case TK_DOTDOT: return "..";
    case TK_DOTDOTEQ: return "..=";
    default: return "?";
    }
}

static void pf_type(Printer *p, const TypeExpr *t) {
    if (!t) return;
    if (t->kind == TX_FN) {
        fputs("Fn(", p->out);
        for (int i = 0; i < t->param_count; i++) {
            if (i) fputs(", ", p->out);
            pf_type(p, t->params[i]);
        }
        fputs(") -> ", p->out);
        if (t->ret) pf_type(p, t->ret);
        else fputs("Void", p->out);
        return;
    }
    fputs(t->name, p->out);
    if (t->gen_count > 0) {
        fputs("<", p->out);
        for (int i = 0; i < t->gen_count; i++) {
            if (i) fputs(", ", p->out);
            pf_type(p, t->gen[i]);
        }
        fputs(">", p->out);
    }
}

static void pf_expr(Printer *p, const Expr *e);

static void pf_expr_inline(Printer *p, const Expr *e) {
    if (!e) return;
    switch (e->kind) {
    case EX_INT: fprintf(p->out, "%lld", (long long)e->as.int_lit.v); break;
    case EX_FLOAT: {
        double v = e->as.float_lit.v;
        if (v == (long long)v && fabs(v) < 1e15) fprintf(p->out, "%lld.0", (long long)v);
        else fprintf(p->out, "%g", v);
        break;
    }
    case EX_STRING: {
        fputc('"', p->out);
        const char *s = e->as.str_lit.raw;
        for (int i = 0; i < e->as.str_lit.len; i++) {
            char c = s[i];
            if (c == '\n') fputs("\\n", p->out);
            else if (c == '\t') fputs("\\t", p->out);
            else if (c == '"') fputs("\\\"", p->out);
            else if (c == '\\') fputs("\\\\", p->out);
            else fputc(c, p->out);
        }
        fputc('"', p->out);
        break;
    }
    case EX_INTERP: {
        fputc('"', p->out);
        for (int i = 0; i < e->as.interp.count; i++) {
            const Expr *part = e->as.interp.parts[i];
            if (part->kind == EX_STRING) {
                const char *s = part->as.str_lit.raw;
                for (int k = 0; k < part->as.str_lit.len; k++) {
                    char c = s[k];
                    if (c == '\n') fputs("\\n", p->out);
                    else if (c == '"') fputs("\\\"", p->out);
                    else if (c == '\\') fputs("\\\\", p->out);
                    else if (c == '{') fputs("\\{", p->out);
                    else if (c == '}') fputs("\\}", p->out);
                    else fputc(c, p->out);
                }
            } else {
                fputs("{", p->out);
                pf_expr_inline(p, part);
                fputs("}", p->out);
            }
        }
        fputc('"', p->out);
        break;
    }
    case EX_BOOL: fputs(e->as.bool_lit.v ? "true" : "false", p->out); break;
    case EX_NIL: fputs("nil", p->out); break;
    case EX_IDENT: fputs(e->as.ident.name, p->out); break;
    case EX_SELF: fputs("self", p->out); break;
    case EX_BINARY:
        fputs("(", p->out);
        pf_expr_inline(p, e->as.bin.l);
        fprintf(p->out, " %s ", op_symbol(e->as.bin.op));
        pf_expr_inline(p, e->as.bin.r);
        fputs(")", p->out);
        break;
    case EX_LOGICAL:
        fputs("(", p->out);
        pf_expr_inline(p, e->as.logic.l);
        fprintf(p->out, " %s ", e->as.logic.op == TK_ANDAND ? "&&" : "||");
        pf_expr_inline(p, e->as.logic.r);
        fputs(")", p->out);
        break;
    case EX_UNARY:
        fprintf(p->out, "%s", e->as.un.op == TK_BANG ? "!" : e->as.un.op == TK_TILDE ? "~" : "-");
        pf_expr_inline(p, e->as.un.e);
        break;
    case EX_ASSIGN:
        pf_expr_inline(p, e->as.assign.target);
        fprintf(p->out, " %s ", lx_token_name(e->as.assign.op));
        pf_expr_inline(p, e->as.assign.value);
        break;
    case EX_INDEX:
        pf_expr_inline(p, e->as.index.obj);
        fputc('[', p->out);
        pf_expr_inline(p, e->as.index.idx);
        fputc(']', p->out);
        break;
    case EX_MEMBER:
        pf_expr_inline(p, e->as.member.obj);
        fprintf(p->out, ".%s", e->as.member.name);
        break;
    case EX_CALL:
        pf_expr_inline(p, e->as.call.callee);
        fputc('(', p->out);
        for (int i = 0; i < e->as.call.arg_count; i++) {
            if (i) fputs(", ", p->out);
            pf_expr_inline(p, e->as.call.args[i]);
        }
        fputc(')', p->out);
        break;
    case EX_NEW:
        fprintf(p->out, "new %s", e->as.new.name);
        fputc('(', p->out);
        for (int i = 0; i < e->as.new.arg_count; i++) {
            if (i) fputs(", ", p->out);
            pf_expr_inline(p, e->as.new.args[i]);
        }
        fputc(')', p->out);
        break;
    case EX_ARRAY:
        fputc('[', p->out);
        for (int i = 0; i < e->as.array.count; i++) {
            if (i) fputs(", ", p->out);
            pf_expr_inline(p, e->as.array.elems[i]);
        }
        fputc(']', p->out);
        break;
    case EX_MAP:
        fputc('[', p->out);
        for (int i = 0; i < e->as.map.count; i++) {
            if (i) fputs(", ", p->out);
            fprintf(p->out, "\"%s\": ", e->as.map.pairs[i].key);
            pf_expr_inline(p, e->as.map.pairs[i].val);
        }
        fputc(']', p->out);
        break;
    case EX_RANGE:
        pf_expr_inline(p, e->as.range.lo);
        fputs(e->as.range.inclusive ? "..=" : "..", p->out);
        pf_expr_inline(p, e->as.range.hi);
        break;
    case EX_LAMBDA:
        fputc('(', p->out);
        for (int i = 0; i < e->as.lambda.param_count; i++) {
            if (i) fputs(", ", p->out);
            fputs(e->as.lambda.params[i].name, p->out);
        }
        fputs(") => ", p->out);
        if (e->as.lambda.is_block) fputs("{ ... }", p->out);
        else pf_expr_inline(p, e->as.lambda.body);
        break;
    case EX_IF:
        fputs("if ", p->out);
        pf_expr_inline(p, e->as.if_expr.cond);
        fputs(" { ... }", p->out);
        break;
    case EX_MATCH:
        fputs("match ... { ... }", p->out);
        break;
    case EX_IS:
        pf_expr_inline(p, e->as.is.e);
        fputs(" is ", p->out);
        pf_type(p, e->as.is.typ);
        break;
    case EX_AS:
        pf_expr_inline(p, e->as.as.e);
        fputs(" as ", p->out);
        pf_type(p, e->as.as.typ);
        break;
    case EX_SUPER:
        fprintf(p->out, "super.%s(...)", e->as.super.name);
        break;
    case EX_AWAIT:
        fputs("await ", p->out);
        pf_expr_inline(p, e->as.await.e);
        break;
    case EX_BLOCK:
        fputs("{ ... }", p->out);
        break;
    }
}

static void pf_fn(Printer *p, const FnDecl *f) {
    pf_indent(p);
    fprintf(p->out, "%s%sfn %s", f->is_private ? "private " : "", f->is_async ? "async " : "", f->name);
    if (f->generic_count > 0) {
        fputc('<', p->out);
        for (int i = 0; i < f->generic_count; i++) {
            if (i) fputs(", ", p->out);
            fputs(f->generics[i], p->out);
        }
        fputc('>', p->out);
    }
    fputc('(', p->out);
    for (int i = 0; i < f->param_count; i++) {
        if (i) fputs(", ", p->out);
        fputs(f->params[i].name, p->out);
        if (f->params[i].typ) {
            fputs(": ", p->out);
            pf_type(p, f->params[i].typ);
        }
    }
    fputs(")", p->out);
    if (f->ret) {
        fputs(" -> ", p->out);
        pf_type(p, f->ret);
    }
    fputs(" {\n", p->out);
    p->indent++;
    if (f->body && f->body->kind == ST_BLOCK)
        for (int i = 0; i < f->body->as.block.count; i++)
            pf_stmt(p, f->body->as.block.stmts[i]);
    p->indent--;
    pf_indent(p);
    fputs("}\n", p->out);
}

static void pf_stmt(Printer *p, const Stmt *s) {
    if (!s) return;
    switch (s->kind) {
    case ST_LET:
        pf_indent(p);
        fprintf(p->out, "%slet %s", s->as.let.is_const ? "const " : "", s->as.let.name);
        if (s->as.let.typ) {
            fputs(": ", p->out);
            pf_type(p, s->as.let.typ);
        }
        if (s->as.let.init) {
            fputs(" = ", p->out);
            pf_expr_inline(p, s->as.let.init);
        }
        fputs("\n", p->out);
        break;
    case ST_EXPR:
        pf_indent(p);
        pf_expr_inline(p, s->as.expr.e);
        fputs("\n", p->out);
        break;
    case ST_BLOCK:
        for (int i = 0; i < s->as.block.count; i++) pf_stmt(p, s->as.block.stmts[i]);
        break;
    case ST_IF: {
        pf_indent(p);
        fputs("if ", p->out);
        pf_expr_inline(p, s->as.if_s.cond);
        fputs(" {\n", p->out);
        p->indent++;
        if (s->as.if_s.then_b)
            for (int i = 0; i < s->as.if_s.then_b->as.block.count; i++)
                pf_stmt(p, s->as.if_s.then_b->as.block.stmts[i]);
        p->indent--;
        pf_indent(p);
        if (s->as.if_s.else_b) {
            fputs("} else ", p->out);
            if (s->as.if_s.else_b->kind == ST_IF) {
                fputs("{\n", p->out);
                p->indent++;
                pf_stmt(p, s->as.if_s.else_b);
                p->indent--;
                pf_indent(p);
                fputs("}\n", p->out);
            } else {
                fputs("{\n", p->out);
                p->indent++;
                for (int i = 0; i < s->as.if_s.else_b->as.block.count; i++)
                    pf_stmt(p, s->as.if_s.else_b->as.block.stmts[i]);
                p->indent--;
                pf_indent(p);
                fputs("}\n", p->out);
            }
        } else {
            fputs("}\n", p->out);
        }
        break;
    }
    case ST_WHILE:
        pf_indent(p);
        fputs("while ", p->out);
        pf_expr_inline(p, s->as.while_s.cond);
        fputs(" {\n", p->out);
        p->indent++;
        for (int i = 0; i < s->as.while_s.body->as.block.count; i++)
            pf_stmt(p, s->as.while_s.body->as.block.stmts[i]);
        p->indent--;
        pf_indent(p);
        fputs("}\n", p->out);
        break;
    case ST_LOOP:
        pf_indent(p);
        fputs("loop {\n", p->out);
        p->indent++;
        for (int i = 0; i < s->as.loop_s.body->as.block.count; i++)
            pf_stmt(p, s->as.loop_s.body->as.block.stmts[i]);
        p->indent--;
        pf_indent(p);
        fputs("}\n", p->out);
        break;
    case ST_FOR:
        pf_indent(p);
        fprintf(p->out, "for %s in ", s->as.for_s.var);
        pf_expr_inline(p, s->as.for_s.iter);
        fputs(" {\n", p->out);
        p->indent++;
        for (int i = 0; i < s->as.for_s.body->as.block.count; i++)
            pf_stmt(p, s->as.for_s.body->as.block.stmts[i]);
        p->indent--;
        pf_indent(p);
        fputs("}\n", p->out);
        break;
    case ST_BREAK: pf_indent(p); fputs("break\n", p->out); break;
    case ST_CONTINUE: pf_indent(p); fputs("continue\n", p->out); break;
    case ST_RETURN:
        pf_indent(p);
        fputs("return", p->out);
        if (s->as.return_s.e) {
            fputc(' ', p->out);
            pf_expr_inline(p, s->as.return_s.e);
        }
        fputs("\n", p->out);
        break;
    case ST_THROW:
        pf_indent(p);
        fputs("throw ", p->out);
        pf_expr_inline(p, s->as.throw_s.e);
        fputs("\n", p->out);
        break;
    case ST_TRY:
        pf_indent(p);
        fputs("try {\n", p->out);
        p->indent++;
        for (int i = 0; i < s->as.try_s.body->as.block.count; i++)
            pf_stmt(p, s->as.try_s.body->as.block.stmts[i]);
        p->indent--;
        for (int i = 0; i < s->as.try_s.catch_count; i++) {
            CatchClause *c = &s->as.try_s.catches[i];
            pf_indent(p);
            fprintf(p->out, "} catch %s", c->var ? c->var : "");
            if (c->typ) {
                fputs(": ", p->out);
                pf_type(p, c->typ);
            }
            fputs(" {\n", p->out);
            p->indent++;
            for (int k = 0; k < c->block->as.block.count; k++)
                pf_stmt(p, c->block->as.block.stmts[k]);
            p->indent--;
        }
        if (s->as.try_s.finally_b) {
            pf_indent(p);
            fputs("} finally {\n", p->out);
            p->indent++;
            for (int i = 0; i < s->as.try_s.finally_b->as.block.count; i++)
                pf_stmt(p, s->as.try_s.finally_b->as.block.stmts[i]);
            p->indent--;
        }
        pf_indent(p);
        fputs("}\n", p->out);
        break;
    case ST_FN: pf_fn(p, s->as.fn_s.fn); break;
    case ST_CLASS: {
        ClassDecl *c = s->as.class_s.cls;
        pf_indent(p);
        fprintf(p->out, "%sclass %s", c->is_private ? "private " : "", c->name);
        if (c->super_name) fprintf(p->out, " extends %s", c->super_name);
        fputs(" {\n", p->out);
        p->indent++;
        for (int i = 0; i < c->field_count; i++) {
            pf_indent(p);
            fprintf(p->out, "%slet %s", c->fields[i].is_const ? "const " : "", c->fields[i].name);
            if (c->fields[i].typ) {
                fputs(": ", p->out);
                pf_type(p, c->fields[i].typ);
            }
            if (c->fields[i].default_expr) {
                fputs(" = ", p->out);
                pf_expr_inline(p, c->fields[i].default_expr);
            }
            fputs("\n", p->out);
        }
        if (c->field_count > 0 && c->method_count > 0) fputc('\n', p->out);
        for (int i = 0; i < c->method_count; i++) pf_fn(p, c->methods[i]);
        p->indent--;
        pf_indent(p);
        fputs("}\n", p->out);
        break;
    }
    case ST_STRUCT: {
        StructDecl *st = s->as.struct_s.st;
        pf_indent(p);
        fprintf(p->out, "%sstruct %s {\n", st->is_private ? "private " : "", st->name);
        p->indent++;
        for (int i = 0; i < st->field_count; i++) {
            pf_indent(p);
            fprintf(p->out, "%slet %s", st->fields[i].is_const ? "const " : "", st->fields[i].name);
            if (st->fields[i].typ) {
                fputs(": ", p->out);
                pf_type(p, st->fields[i].typ);
            }
            if (st->fields[i].default_expr) {
                fputs(" = ", p->out);
                pf_expr_inline(p, st->fields[i].default_expr);
            }
            fputs("\n", p->out);
        }
        p->indent--;
        pf_indent(p);
        fputs("}\n", p->out);
        break;
    }
    case ST_IMPORT:
        pf_indent(p);
        if (s->as.import.from_style) {
            fprintf(p->out, "from %s import ", s->as.import.module);
            for (int i = 0; i < s->as.import.name_count; i++)
                fprintf(p->out, "%s%s", s->as.import.names[i], i + 1 < s->as.import.name_count ? ", " : "");
            fputs("\n", p->out);
        } else {
            fprintf(p->out, "import %s\n", s->as.import.module);
        }
        break;
    case ST_EMPTY:
        break;
    }
}

static bool file_needs_blank_line(const Stmt *a) {
    return a->kind == ST_FN || a->kind == ST_CLASS || a->kind == ST_STRUCT;
}

int farx_fmt(const char **files, int nfiles, bool check_only) {
    int failures = 0;
    for (int i = 0; i < nfiles; i++) {
        size_t len;
        char *src = read_file_or_null(files[i], &len);
        if (!src) { fprintf(stderr, "fmt: cannot read %s\n", files[i]); failures++; continue; }
        Arena a;
        arena_init(&a);
        Errors errs;
        memset(&errs, 0, sizeof(errs));
        TokenArray ta;
        lx_tokenize(src, files[i], &a, &ta, &errs);
        Program *prog = errs.len ? NULL : ps_parse(&ta, files[i], &a, &errs);
        if (!prog || errs.len) {
            errors_print(&errs);
            failures++;
            errors_free(&errs);
            arena_free(&a);
            free(src);
            da_free(&ta);
            continue;
        }
        StrBuf sb;
        sb_init(&sb);
        FILE *mem = fopen("/dev/null", "w"); /* placeholder; print via sb */
        (void)mem;
        /* print into stdout-captured buffer using fmemopen if available */
        Printer p;
        char *buf = NULL;
        size_t buf_len = 0;
        FILE *f2 = open_memstream(&buf, &buf_len);
        p.out = f2;
        p.indent = 0;
        for (int k = 0; k < prog->count; k++) {
            pf_stmt(&p, prog->items[k]);
            if (file_needs_blank_line(prog->items[k]) &&
                k + 1 < prog->count)
                fputc('\n', f2);
        }
        fclose(f2);

        if (check_only) {
            if (buf_len != len || memcmp(buf, src, buf_len) != 0) {
                fprintf(stderr, "fmt: %s is not formatted (run 'farx fmt %s')\n", files[i], files[i]);
                failures++;
            }
        } else {
            FILE *out = fopen(files[i], "wb");
            if (!out) { fprintf(stderr, "fmt: cannot write %s\n", files[i]); failures++; }
            else {
                fwrite(buf, 1, buf_len, out);
                fclose(out);
                printf("formatted %s\n", files[i]);
            }
        }
        free(buf);
        errors_free(&errs);
        arena_free(&a);
        free(src);
        da_free(&ta);
    }
    return failures ? 1 : 0;
}

/* ================================================================== */
/* Linter                                                             */
/* ================================================================== */
typedef struct {
    const char *file;
    int warnings;
} Linter;

static bool is_camel_case(const char *s) {
    return (s[0] >= 'a' && s[0] <= 'z') || s[0] == '_';
}
static bool is_pascal_case(const char *s) {
    return s[0] >= 'A' && s[0] <= 'Z';
}
static bool is_upper_snake(const char *s) {
    for (const char *p = s; *p; p++)
        if (*p >= 'a' && *p <= 'z') return false;
    return true;
}

static void lint_warn(Linter *L, int line, const char *rule, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    StrBuf sb; sb_init(&sb); sb_vprintf(&sb, fmt, ap); va_end(ap);
    fprintf(stderr, "%s:%d: warning [%s] %s\n", L->file, line, rule, sb.data ? sb.data : "");
    sb_free(&sb);
    L->warnings++;
}

static void lint_expr(Linter *L, const Expr *e);

static void lint_stmt(Linter *L, const Stmt *s);

static void lint_expr(Linter *L, const Expr *e) {
    if (!e) return;
    switch (e->kind) {
    case EX_ASSIGN:
        lint_expr(L, e->as.assign.target);
        lint_expr(L, e->as.assign.value);
        break;
    case EX_BINARY:
        lint_expr(L, e->as.bin.l);
        lint_expr(L, e->as.bin.r);
        break;
    case EX_LOGICAL:
        lint_expr(L, e->as.logic.l);
        lint_expr(L, e->as.logic.r);
        break;
    case EX_UNARY: lint_expr(L, e->as.un.e); break;
    case EX_INDEX:
        lint_expr(L, e->as.index.obj);
        lint_expr(L, e->as.index.idx);
        break;
    case EX_MEMBER: lint_expr(L, e->as.member.obj); break;
    case EX_CALL:
        lint_expr(L, e->as.call.callee);
        for (int i = 0; i < e->as.call.arg_count; i++) lint_expr(L, e->as.call.args[i]);
        break;
    case EX_NEW:
        for (int i = 0; i < e->as.new.arg_count; i++) lint_expr(L, e->as.new.args[i]);
        break;
    case EX_ARRAY:
        for (int i = 0; i < e->as.array.count; i++) lint_expr(L, e->as.array.elems[i]);
        break;
    case EX_MAP:
        for (int i = 0; i < e->as.map.count; i++) lint_expr(L, e->as.map.pairs[i].val);
        break;
    case EX_RANGE:
        lint_expr(L, e->as.range.lo);
        lint_expr(L, e->as.range.hi);
        break;
    case EX_LAMBDA:
        lint_expr(L, e->as.lambda.body);
        break;
    case EX_IF:
        lint_expr(L, e->as.if_expr.cond);
        if (e->as.if_expr.then_b)
            for (int i = 0; i < e->as.if_expr.then_b->as.block.count; i++)
                lint_stmt(L, e->as.if_expr.then_b->as.block.stmts[i]);
        if (e->as.if_expr.else_b)
            for (int i = 0; i < e->as.if_expr.else_b->as.block.count; i++)
                lint_stmt(L, e->as.if_expr.else_b->as.block.stmts[i]);
        break;
    case EX_MATCH:
        lint_expr(L, e->as.match.subject);
        for (int i = 0; i < e->as.match.arm_count; i++) {
            if (e->as.match.arms[i].guard) lint_expr(L, e->as.match.arms[i].guard);
            lint_expr(L, e->as.match.arms[i].body);
        }
        break;
    case EX_IS: lint_expr(L, e->as.is.e); break;
    case EX_AS: lint_expr(L, e->as.as.e); break;
    case EX_SUPER:
        for (int i = 0; i < e->as.super.arg_count; i++) lint_expr(L, e->as.super.args[i]);
        break;
    case EX_AWAIT: lint_expr(L, e->as.await.e); break;
    case EX_BLOCK:
        for (int i = 0; i < e->as.block.count; i++) lint_stmt(L, e->as.block.stmts[i]);
        break;
    case EX_INTERP:
        for (int i = 0; i < e->as.interp.count; i++) lint_expr(L, e->as.interp.parts[i]);
        break;
    default:
        break;
    }
}

static void lint_stmt(Linter *L, const Stmt *s) {
    if (!s) return;
    switch (s->kind) {
    case ST_LET:
        if (s->as.let.name && !is_camel_case(s->as.let.name))
            lint_warn(L, s->line, "naming", "variable '%s' should use camelCase", s->as.let.name);
        if (s->as.let.init) lint_expr(L, s->as.let.init);
        break;
    case ST_EXPR: lint_expr(L, s->as.expr.e); break;
    case ST_BLOCK:
        for (int i = 0; i < s->as.block.count; i++) lint_stmt(L, s->as.block.stmts[i]);
        break;
    case ST_IF:
        lint_expr(L, s->as.if_s.cond);
        if (s->as.if_s.then_b)
            for (int i = 0; i < s->as.if_s.then_b->as.block.count; i++)
                lint_stmt(L, s->as.if_s.then_b->as.block.stmts[i]);
        if (s->as.if_s.else_b) lint_stmt(L, s->as.if_s.else_b);
        break;
    case ST_WHILE:
        lint_expr(L, s->as.while_s.cond);
        for (int i = 0; i < s->as.while_s.body->as.block.count; i++)
            lint_stmt(L, s->as.while_s.body->as.block.stmts[i]);
        break;
    case ST_LOOP:
        for (int i = 0; i < s->as.loop_s.body->as.block.count; i++)
            lint_stmt(L, s->as.loop_s.body->as.block.stmts[i]);
        break;
    case ST_FOR:
        lint_expr(L, s->as.for_s.iter);
        for (int i = 0; i < s->as.for_s.body->as.block.count; i++)
            lint_stmt(L, s->as.for_s.body->as.block.stmts[i]);
        break;
    case ST_RETURN: lint_expr(L, s->as.return_s.e); break;
    case ST_THROW: lint_expr(L, s->as.throw_s.e); break;
    case ST_TRY:
        for (int i = 0; i < s->as.try_s.body->as.block.count; i++)
            lint_stmt(L, s->as.try_s.body->as.block.stmts[i]);
        for (int i = 0; i < s->as.try_s.catch_count; i++) {
            if (s->as.try_s.catches[i].block->as.block.count == 0)
                lint_warn(L, s->as.try_s.catches[i].line, "empty-catch",
                          "empty catch block swallows errors silently");
            for (int k = 0; k < s->as.try_s.catches[i].block->as.block.count; k++)
                lint_stmt(L, s->as.try_s.catches[i].block->as.block.stmts[k]);
        }
        if (s->as.try_s.finally_b)
            for (int i = 0; i < s->as.try_s.finally_b->as.block.count; i++)
                lint_stmt(L, s->as.try_s.finally_b->as.block.stmts[i]);
        break;
    case ST_FN: {
        FnDecl *f = s->as.fn_s.fn;
        if (!is_camel_case(f->name))
            lint_warn(L, f->line, "naming", "function '%s' should use camelCase", f->name);
        if (f->body)
            for (int i = 0; i < f->body->as.block.count; i++)
                lint_stmt(L, f->body->as.block.stmts[i]);
        break;
    }
    case ST_CLASS: {
        ClassDecl *c = s->as.class_s.cls;
        if (!is_pascal_case(c->name))
            lint_warn(L, c->line, "naming", "class '%s' should use PascalCase", c->name);
        for (int i = 0; i < c->method_count; i++) {
            if (c->methods[i]->body)
                for (int k = 0; k < c->methods[i]->body->as.block.count; k++)
                    lint_stmt(L, c->methods[i]->body->as.block.stmts[k]);
        }
        break;
    }
    case ST_STRUCT:
        if (!is_pascal_case(s->as.struct_s.st->name))
            lint_warn(L, s->as.struct_s.st->line, "naming",
                      "struct '%s' should use PascalCase", s->as.struct_s.st->name);
        break;
    case ST_IMPORT:
        if (!is_camel_case(s->as.import.module))
            lint_warn(L, s->line, "naming", "module name should use camelCase");
        break;
    default:
        break;
    }
}

int farx_lint(const char **files, int nfiles, bool strict) {
    int errors = 0;
    for (int i = 0; i < nfiles; i++) {
        size_t len;
        char *src = read_file_or_null(files[i], &len);
        if (!src) { fprintf(stderr, "lint: cannot read %s\n", files[i]); errors++; continue; }
        Arena a;
        arena_init(&a);
        Errors errs;
        memset(&errs, 0, sizeof(errs));
        TokenArray ta;
        lx_tokenize(src, files[i], &a, &ta, &errs);
        Program *prog = errs.len ? NULL : ps_parse(&ta, files[i], &a, &errs);
        if (!prog || errs.len) {
            errors_print(&errs);
            errors++;
        } else {
            Linter L = { files[i], 0 };
            for (int k = 0; k < prog->count; k++) lint_stmt(&L, prog->items[k]);
            if (strict && L.warnings > 0) errors++;
        }
        errors_free(&errs);
        arena_free(&a);
        free(src);
        da_free(&ta);
    }
    return errors ? 1 : 0;
}

/* ================================================================== */
/* Package manager                                                    */
/* ================================================================== */
static bool read_toml_field(const char *toml, const char *section, const char *key,
                            char *out, size_t out_sz) {
    char needle[128];
    snprintf(needle, sizeof(needle), "[%s]", section);
    const char *sec = strstr(toml, needle);
    if (!sec) return false;
    snprintf(needle, sizeof(needle), "\n%s", key);
    const char *k = strstr(sec, needle);
    if (!k) return false;
    k += strlen(needle);
    while (*k == ' ' || *k == '\t') k++;
    if (*k != '=') return false;
    k++;
    while (*k == ' ') k++;
    bool quoted = *k == '"';
    if (quoted) k++;
    size_t i = 0;
    while (*k && (quoted ? *k != '"' : (*k != '\n' && *k != ' ')) && i < out_sz - 1)
        out[i++] = *k++;
    out[i] = 0;
    return true;
}

int farx_pkg(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr, "usage: farx pkg <init|add|install|list|run> [args]\n");
        return 1;
    }
    const char *cmd = argv[0];

    if (strcmp(cmd, "init") == 0) {
        char name[128] = "myapp";
        if (argc >= 2) snprintf(name, sizeof(name), "%s", argv[1]);
        FILE *f = fopen("farx.toml", "wb");
        if (!f) { perror("farx.toml"); return 1; }
        fprintf(f,
                "[package]\n"
                "name = \"%s\"\n"
                "version = \"0.1.0\"\n"
                "entry = \"main.fx\"\n"
                "\n"
                "[dependencies]\n",
                name);
        fclose(f);
        if (access("main.fx", F_OK) != 0) {
            FILE *m = fopen("main.fx", "wb");
            fprintf(m,
                    "fn main() {\n"
                    "    print(\"Hello from {sys.platform()}!\")\n"
                    "}\n");
            fclose(m);
        }
        printf("created package '%s' (farx.toml + main.fx)\n", name);
        return 0;
    }

    if (strcmp(cmd, "add") == 0) {
        if (argc < 2) { fprintf(stderr, "usage: farx pkg add <name=path|name=git-url>\n"); return 1; }
        char spec[512];
        snprintf(spec, sizeof(spec), "%s", argv[1]);
        char *eq = strchr(spec, '=');
        if (!eq) { fprintf(stderr, "dependency must be name=path or name=git-url\n"); return 1; }
        *eq = 0;
        const char *name = spec;
        const char *source = eq + 1;
        size_t toml_len;
        char *toml = read_file_or_null("farx.toml", &toml_len);
        if (!toml) { fprintf(stderr, "no farx.toml — run 'farx pkg init' first\n"); return 1; }
        FILE *f = fopen("farx.toml", "ab");
        fprintf(f, "%s = { path = \"%s\" }\n", name, source);
        fclose(f);
        printf("added dependency '%s' -> %s\n", name, source);
        free(toml);
        return 0;
    }

    if (strcmp(cmd, "install") == 0) {
        size_t toml_len;
        char *toml = read_file_or_null("farx.toml", &toml_len);
        if (!toml) { fprintf(stderr, "no farx.toml found\n"); return 1; }
        /* find [dependencies] section lines */
        const char *deps = strstr(toml, "[dependencies]");
        if (!deps) { printf("no dependencies\n"); free(toml); return 0; }
        mkdir("farx_modules", 0755);
        const char *p = deps + strlen("[dependencies]");
        int installed = 0;
        while (p && *p) {
            const char *eol = strchr(p, '\n');
            if (!eol) break;
            char line[512];
            size_t ll = (size_t)(eol - p);
            if (ll > 511) ll = 511;
            memcpy(line, p, ll);
            line[ll] = 0;
            p = eol + 1;
            if (line[0] == '[' || line[0] == '#' || line[0] == 0) break;
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = 0;
            char *name = line;
            /* trim name */
            while (*name == ' ') name++;
            char *path_start = strstr(eq + 1, "path = \"");
            char *git_start = strstr(eq + 1, "git = \"");
            const char *src = NULL;
            bool is_git = false;
            if (path_start) src = path_start + strlen("path = \"");
            else if (git_start) { src = git_start + strlen("git = \""); is_git = true; }
            if (!src) continue;
            char *endq = strchr(src, '"');
            if (endq) *endq = 0;
            printf("installing %s from %s...\n", name, src);
            char dest[600];
            snprintf(dest, sizeof(dest), "farx_modules/%s", name);
            char cmdstr[1300];
            snprintf(cmdstr, sizeof(cmdstr), "rm -rf \"%s\" && mkdir -p \"farx_modules\"", dest);
            if (system(cmdstr) != 0) { /* best effort */
            }
            if (is_git) {
                snprintf(cmdstr, sizeof(cmdstr),
                         "git clone --depth 1 \"%s\" \"%s\" 2>/dev/null", src, dest);
            } else {
                snprintf(cmdstr, sizeof(cmdstr),
                         "cp -r \"%s/.\" \"%s\" 2>/dev/null || cp -r \"%s\" \"%s\"", src, dest, src, dest);
            }
            if (system(cmdstr) == 0) installed++;
            else fprintf(stderr, "warning: could not fetch %s\n", name);
        }
        printf("installed %d package(s) into farx_modules/\n", installed);
        free(toml);
        return 0;
    }

    if (strcmp(cmd, "list") == 0) {
        size_t toml_len;
        char *toml = read_file_or_null("farx.toml", &toml_len);
        if (!toml) { fprintf(stderr, "no farx.toml found\n"); return 1; }
        char name[128], version[64], entry[128];
        if (read_toml_field(toml, "package", "name", name, sizeof(name)))
            printf("package: %s\n", name);
        if (read_toml_field(toml, "package", "version", version, sizeof(version)))
            printf("version: %s\n", version);
        if (read_toml_field(toml, "package", "entry", entry, sizeof(entry)))
            printf("entry:   %s\n", entry);
        const char *deps = strstr(toml, "[dependencies]");
        printf("dependencies:\n");
        if (deps) {
            const char *p = deps + 14;
            while (p && *p) {
                const char *eol = strchr(p, '\n');
                if (!eol) break;
                if (*p != '#' && *p != '[' && p < eol && *p != 0 && *p != ' ')
                    printf("  %.*s\n", (int)(eol - p), p);
                if (*eol == '[') break;
                p = eol + 1;
            }
        }
        free(toml);
        return 0;
    }

    if (strcmp(cmd, "run") == 0) {
        size_t toml_len;
        char *toml = read_file_or_null("farx.toml", &toml_len);
        if (!toml) { fprintf(stderr, "no farx.toml found\n"); return 1; }
        char entry[128];
        if (!read_toml_field(toml, "package", "entry", entry, sizeof(entry)))
            snprintf(entry, sizeof(entry), "main.fx");
        free(toml);
        pipeline_add_search_path("farx_modules");
        CompileOptions opts;
        memset(&opts, 0, sizeof(opts));
        Errors errs;
        memset(&errs, 0, sizeof(errs));
        BcModule *m = pipeline_compile_file(entry, opts, &errs);
        if (!m || errs.len) {
            errors_print(&errs);
            errors_free(&errs);
            return 1;
        }
        errors_free(&errs);
        VM *vm = pipeline_create_vm();
        vm->sys_argc = argc;
        vm->sys_args = argv;
        int code = vm_run_module(vm, m, argc, argv);
        vm_destroy(vm);
        return code;
    }

    fprintf(stderr, "unknown pkg command '%s'\n", cmd);
    return 1;
}
