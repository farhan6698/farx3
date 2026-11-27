/*
 * Farx - Command line entry point.
 *
 * Usage:
 *   farx run <file.fx>          compile & execute a program
 *   farx build <file.fx> [-o out.fxm]
 *   farx exec <file.fxm>        run precompiled bytecode
 *   farx repl                   interactive shell
 *   farx fmt <files...>         format source files
 *   farx fmt --check <files...> verify formatting
 *   farx lint <files...>        static analysis warnings
 *   farx pkg <init|add|install|list|run>
 *   farx version / help
 *
 * Debug flags (with run): --tokens --ast --ir --bc --no-opt --gc-stats
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#include "farx.h"
#include "lexer/lexer.h"
#include "parser/parser.h"
#include "ast/ast.h"
#include "semantic/sema.h"
#include "ir/ir.h"
#include "codegen/codegen.h"
#include "compiler/bytecode.h"
#include "compiler/pipeline.h"
#include "runtime/vm.h"

extern int farx_repl(void);
extern int farx_fmt(const char **files, int nfiles, bool check_only);
extern int farx_lint(const char **files, int nfiles, bool strict);
extern int farx_pkg(int argc, char **argv);
extern void pipeline_add_search_path(const char *path);

static void usage(FILE *out) {
    fprintf(out,
        "Farx %s — a modern, memory-safe programming language\n"
        "\n"
        "usage: farx <command> [args]\n"
        "\n"
        "commands:\n"
        "  run <file.fx>        compile and execute a program\n"
        "  build <file.fx>      compile to a .fxm bytecode file\n"
        "  exec <file.fxm>      run precompiled bytecode\n"
        "  repl                 start the interactive shell\n"
        "  fmt <files...>       format source files (--check to verify)\n"
        "  lint <files...>      static analysis (--strict to fail on warnings)\n"
        "  pkg <cmd>            package manager (init|add|install|list|run)\n"
        "  version              print version information\n"
        "  help                 show this message\n"
        "\n"
        "run flags:\n"
        "  --tokens  --ast  --ir  --bc  --no-opt  --gc-stats\n",
        FARX_VERSION);
}

static void print_gc_stats(VM *vm) {
    fprintf(stderr, "[gc] cycles: %zu, live bytes: %zu\n", vm->gc_cycles, vm->bytes_allocated);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        usage(stderr);
        return 1;
    }
    const char *cmd = argv[1];

    if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 || strcmp(cmd, "-h") == 0) {
        usage(stdout);
        return 0;
    }
    if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0 || strcmp(cmd, "-v") == 0) {
        printf("Farx %s (%s)\n", FARX_VERSION,
#if defined(__ANDROID__)
            "android"
#elif defined(__APPLE__)
            "macos"
#elif defined(_WIN32)
            "windows"
#else
            "linux"
#endif
        );
        return 0;
    }
    if (strcmp(cmd, "repl") == 0) return farx_repl();
    if (strcmp(cmd, "pkg") == 0) return farx_pkg(argc - 2, argv + 2);
    if (strcmp(cmd, "fmt") == 0) {
        bool check = false;
        const char *files[256];
        int nf = 0;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--check") == 0) check = true;
            else if (nf < 256) files[nf++] = argv[i];
        }
        if (nf == 0) { fprintf(stderr, "fmt: no files given\n"); return 1; }
        return farx_fmt(files, nf, check);
    }
    if (strcmp(cmd, "lint") == 0) {
        bool strict = false;
        const char *files[256];
        int nf = 0;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--strict") == 0) strict = true;
            else if (nf < 256) files[nf++] = argv[i];
        }
        if (nf == 0) { fprintf(stderr, "lint: no files given\n"); return 1; }
        return farx_lint(files, nf, strict);
    }

    if (strcmp(cmd, "build") == 0) {
        if (argc < 3) { fprintf(stderr, "usage: farx build <file.fx> [-o out.fxm]\n"); return 1; }
        const char *in = argv[2];
        char out[1024];
        snprintf(out, sizeof(out), "%.*s.fxm", (int)(strlen(in) - 3), in);
        for (int i = 3; i < argc; i++)
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
                snprintf(out, sizeof(out), "%s", argv[++i]);
        CompileOptions opts;
        memset(&opts, 0, sizeof(opts));
        Errors errs;
        memset(&errs, 0, sizeof(errs));
        BcModule *m = pipeline_compile_file(in, opts, &errs);
        if (!m || errs.len) {
            errors_print(&errs);
            errors_free(&errs);
            return 1;
        }
        errors_free(&errs);
        size_t len;
        u8 *data = bc_serialize(m, &len);
        if (!write_file_atomic(out, (const char *)data, len)) {
            fprintf(stderr, "build: cannot write %s\n", out);
            return 1;
        }
        printf("built %s (%zu bytes, %d functions, %d classes)\n",
               out, len, m->fn_count, m->class_count);
        free(data);
        return 0;
    }

    if (strcmp(cmd, "exec") == 0) {
        if (argc < 3) { fprintf(stderr, "usage: farx exec <file.fxm>\n"); return 1; }
        size_t len;
        char *data = read_file_or_null(argv[2], &len);
        if (!data) { fprintf(stderr, "exec: cannot read %s\n", argv[2]); return 1; }
        BcModule *m = bc_deserialize((const u8 *)data, len);
        free(data);
        if (!m) { fprintf(stderr, "exec: invalid bytecode file\n"); return 1; }
        VM *vm = pipeline_create_vm();
        vm->sys_argc = argc - 3;
        vm->sys_args = argv + 3;
        int code = vm_run_module(vm, m, argc, argv);
        vm_destroy(vm);
        bc_module_free(m);
        return code;
    }

    if (strcmp(cmd, "run") == 0) {
        const char *file = NULL;
        CompileOptions opts;
        memset(&opts, 0, sizeof(opts));
        const char *rest[64];
        int nrest = 0;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--tokens") == 0) opts.dump_tokens = true;
            else if (strcmp(argv[i], "--ast") == 0) opts.dump_ast = true;
            else if (strcmp(argv[i], "--ir") == 0) opts.dump_ir = true;
            else if (strcmp(argv[i], "--bc") == 0) opts.dump_bc = true;
            else if (strcmp(argv[i], "--no-opt") == 0) opts.no_opt = true;
            else if (strcmp(argv[i], "--gc-stats") == 0) opts.gc_stats = true;
            else if (!file) file = argv[i];
            else if (nrest < 64) rest[nrest++] = argv[i];
        }
        if (!file) {
            fprintf(stderr, "usage: farx run <file.fx> [args...]\n");
            return 1;
        }
        Errors errs;
        memset(&errs, 0, sizeof(errs));
        BcModule *m = pipeline_compile_file(file, opts, &errs);
        if (!m || errs.len) {
            errors_print(&errs);
            errors_free(&errs);
            return 1;
        }
        errors_free(&errs);
        VM *vm = pipeline_create_vm();
        vm->sys_argc = nrest;
        vm->sys_args = (char **)rest;
        int code = vm_run_module(vm, m, argc, argv);
        if (opts.gc_stats) print_gc_stats(vm);
        vm_destroy(vm);
        return code;
    }

    fprintf(stderr, "farx: unknown command '%s' (try 'farx help')\n", cmd);
    return 1;
}
