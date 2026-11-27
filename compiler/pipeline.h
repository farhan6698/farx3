/*
 * Farx - Compiler pipeline driver.
 *
 * Wires lexer -> parser -> sema -> IR -> codegen together, resolves
 * imports (local files, embedded stdlib, native modules, packages),
 * and exposes compile-and-run entry points used by the CLI.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_PIPELINE_H
#define FARX_PIPELINE_H

#include "farx.h"
#include "compiler/bytecode.h"
#include "runtime/vm.h"

typedef struct {
    bool dump_tokens;
    bool dump_ast;
    bool dump_ir;
    bool dump_bc;
    bool no_opt;
    bool gc_stats;
} CompileOptions;

/* Compile a source file (and its imports) to a BcModule. */
BcModule *pipeline_compile_file(const char *path, CompileOptions opts, Errors *errs);

/* Compile in-memory source (module name given explicitly). */
BcModule *pipeline_compile_source(const char *source, const char *module_name,
                                  const char *virtual_path, CompileOptions opts,
                                  Arena *a, Errors *errs);

/* VM factory with stdlib/import hooks installed. */
VM *pipeline_create_vm(void);

#endif
