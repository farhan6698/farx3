# Changelog

All notable changes to Farx are documented here.

## [1.0.0] — 2026-11-27

The first complete release of the Farx language and toolchain.

### Language
- Static typing with inference; `Int`, `Float`, `String`, `Bool`,
  `Array<T>`, `Map<K,V>`, `Range`, `Future<T>`, `Fn(...) -> T`, `Any`
- Functions, first-class function values, nested functions, closures
  with upvalues, lambdas with context-driven parameter inference
- Classes with inheritance, `init`, `self`, `super`; value-type structs
- Generics on functions with call-site binding and lambda unification
- Pattern matching: literals, or-patterns, bindings, guards, `is`-type
  and array patterns with rest
- Exceptions: `throw` / `try` / typed `catch` / `finally` (works across
  `return`, `break`, `continue`)
- `async` / `await` / `spawn` on a single-threaded event loop with
  timers and non-blocking I/O
- String interpolation `{expr}` with escape-aware nested parsing
- Modules: `import`, `from ... import`, `private`, cycle detection
- Semicolon-free syntax with same-line operator rule

### Compiler
- Full pipeline: lexer → parser → AST → semantic/type checker → IR →
  optimizer → register bytecode, with dump flags for every stage
- `.fxm` bytecode container with versioned serialization
- Error recovery: all parse errors in one pass, with snippets

### Runtime
- Register bytecode VM with mark-sweep GC
- Event-loop scheduler: tasks, timers, poll-driven sockets, deadlock
  detection, stack traces

### Standard library
- Builtins: print/str/int/float/len/type_of/assert/panic/spawn
- Native modules: fs, sys, time, json, math, http (async), net (async)
- Embedded Farx modules: collections, strings, html, test, fmtstr

### Tools
- `farx` CLI: run, build, exec, repl, fmt, lint, pkg
- Formatter (idempotent, `--check`), linter, package manager with
  path/git dependencies
- VS Code extension: grammar, snippets, language configuration

### Platforms
- Linux, macOS, Windows (MSYS2), Android (Termux + APK via CI)
