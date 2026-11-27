/*
 * Farx - Code generator API.
 *
 * Copyright (c) 2026 The Farx Authors. MIT License.
 */
#ifndef FARX_CODEGEN_H
#define FARX_CODEGEN_H

#include "farx.h"
#include "ir/ir.h"
#include "compiler/bytecode.h"

BcModule *cg_compile(IrModule *ir, const char *file);

#endif
