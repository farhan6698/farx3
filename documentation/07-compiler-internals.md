# Farx Compiler Internals

Farx is a classic seven-stage compiler with a register bytecode VM.
Every stage is a separate C module with a clean interface, so each can
be tested, dumped and improved independently.

```
source.fx
   │  lexer/lexer.c          → tokens (line:col tracked)
   ▼
   │  parser/parser*.c       → AST (arena-allocated, error recovery)
   ▼
   │  semantic/*.c           → resolved decls + typed AST (Expr.ty)
   ▼
   │  ir/ir*.c               → register IR + symbolic labels
   │  ir/ir_opt.c            → const folding, jump threading, dead ops
   ▼
   │  codegen/codegen.c      → register bytecode + line tables
   ▼
   │  compiler/bytecode.c    → BcModule, .fxm (de)serialization
   ▼
   │  runtime/vm.c           → interpreter, exceptions, event loop
   ▼
stdout
```

## 1. Lexer

Hand-written scanner producing a flat `TokenArray`. Notable behaviors:

- Exact line/column on every token flows through the whole pipeline —
  errors and stack traces point at real source positions.
- Interpolation-aware string scanning: `{...}` holes may contain nested
  strings and braces (the scanner tracks depth and escapes).
- Compound operators (`<<=`, `..=`) are matched longest-first.

## 2. Parser

Recursive descent for statements + Pratt precedence climbing for
expressions. Key design points:

- **Same-line rule** — a binary operator must be on the same line as its
  left operand unless inside `(`/`[` — this is what makes optional
  semicolons unambiguous.
- **Lambda sugar** — `x => e`, `(a, b) => e`, `=> { ... }`; the parser
  speculatively re-parses parenthesized groups as parameter lists.
- **String interpolation** — done in the parser: a string with holes
  becomes an `EX_INTERP` whose parts are strings and parsed expressions
  (each hole is tokenized and parsed as a sub-expression with adjusted
  line numbers).
- **Error recovery** — after a syntax error the parser syncs to the next
  statement boundary so one compile reports every problem.
- **`>>` splitting** — nested generics `Array<Array<T>>` synthesize two
  `>` tokens from one `>>`.

## 3. Semantic analysis

Two module-level passes plus per-body checking:

1. **Pass 1a** — imports (resolved against the module registry + native
   modules), class/struct names.
2. **Pass 1b** — function signatures: parameter types resolved, return
   types either annotated or inferred by a quiet pre-pass over the body.
3. **Pass 2** — bodies: scope/symbol tracking (a unified `Decl` covers
   variables, params, functions, classes, fields), type checking with
   inference, generic binding at call sites, class rules (fields assigned
   in `init`, inheritance cycles), const enforcement.

Types (`SType`) annotate the AST in place (`Expr.ty`); the IR and VM stay
dynamically typed for speed while the static checker guarantees programs.

Generic calls bind type variables from arguments, unify lambda signatures
against expected `Fn` types, then substitute through the return type.

## 4. IR

Register-based, three-address style with symbolic labels:

- One `IrFunc` per function/method/lambda/field-default, all collected in
  an `IrModule` (index 0 = module initializer).
- Scope maps bind each `Decl` to a virtual register; registers are
  reclaimed when scopes exit (high-water mark sizes the frame).
- **Upvalues**: referencing an outer local records descriptors on every
  intermediate function (`from_parent_slot` + index) — Lua-style.
- Exceptions compile to `TRY_ENTER/TRY_EXIT` regions; `finally` uses a
  pending-completion protocol (`return`/`break`/`continue`/`throw` are
  intercepted by the runtime, executed by `FINALLY_RESUME`).
- `match` compiles to decision chains; or-patterns fall through
  alternative-by-alternative.

**Optimizer** (`ir_opt.c`): constant folding (int/float paths),
jump threading to fixpoint, NOP removal.

## 5. Codegen & bytecode

IR registers map 1:1 to frame slots; labels resolve to relative offsets
via a fixup pass. The `BcModule` container holds:

- a deduplicated constant pool (strings, ints, floats),
- `BcFn` entries: name, arity, slot count, upvalue count, async flag,
  code bytes, per-instruction line table,
- `BcClass` metadata: flattened field names, default-value function ids,
  method table, super name.

**`.fxm` serialization** (`bc_serialize`): `FARXBC01` magic, version,
then constants → functions → classes. `farx build` writes it;
`bc_deserialize` validates and loads it.

## 6. Runtime

- **Values**: tagged union `NIL | BOOL | INT | FLOAT | OBJ`; objects are
  strings, arrays, ordered maps, ranges, iterators, closures, natives,
  bound methods, classes, instances, modules, futures.
- **GC**: mark-sweep over a linked object list; roots are task frames,
  open upvalues, module globals, timers and the protect stack. Triggered
  by an allocation threshold, then re-tuned to 2× live bytes.
- **Frames**: each call owns a slot array; `Frame.caller` chains;
  closures share the closure object's upvalue array; returning closes
  open upvalues pointing into the frame.
- **Exceptions**: `throw` walks the try-stack per frame, then frames —
  recording a traceback (function, file, line) as it unwinds.
- **Event loop**: tasks with independent frame chains; a ready queue,
  timer heap and poll(2)-driven socket operations. `await` suspends the
  task (its `ip` rewinds to re-execute the `AWAIT`), the scheduler runs
  everything until all tasks finish, and detects deadlocks.
- **Method dispatch**: builtin method tables for arrays/strings/maps,
  class method walks through flattened inheritance, module namespaces,
  and native-instance hooks for `http.Response` / `net.TcpSocket`.

## 7. Embedding the stdlib

`scripts/embed_stdlib.py` generates `compiler/stdlib_embed.c` containing
every `standard_library/*.fx` source as a C string — the binary carries
its own standard library, which is what makes the Android build trivial
(no assets, no paths).

## 8. Adding a feature — checklist

1. Lexer token (if new syntax) → `lexer/lexer.c`
2. AST node → `ast/ast.h`, parser → `parser/`
3. Sema rules → `semantic/semantic*.c`
4. IR lowering → `ir/ir.c` (+ new `IrKind`)
5. Codegen → `codegen/codegen.c` (+ new `BcOp`) and VM → `runtime/vm.c`
6. Disassembler cases → `compiler/bytecode.c`
7. Tests → `tests/integration/` and `tests/scripts/run_tests.sh`
