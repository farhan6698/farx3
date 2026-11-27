# Farx Roadmap

Farx 1.0 is a complete, working language. This is where it goes next.

## 1.1 — Language ergonomics

- [ ] `Optional<T>` with `?.` and `??` (replacing `get_or` patterns)
- [ ] Tuples and destructuring (`let (a, b) = pair`)
- [ ] Class-level generics (`class Box<T>`)
- [ ] String interpolation in patterns and match subjects on any type
- [ ] Integer division/`div_mod` intrinsics, saturating math

## 1.2 — Type system

- [ ] Traits / interfaces with default methods
- [ ] Operator overloading for user types
- [ ] Enumerations (`enum` with payloads) — integrate with `match`
- [ ] Error hierarchies: built-in `Error` class + typed `catch` everywhere

## 1.3 — Runtime

- [ ] Generational GC (nursery + promote) to cut pause times
- [ ] Inline caches for property access and method dispatch
- [ ] Superinstruction profiling (pair opcodes) for hot loops
- [ ] Worker threads with message-passing channels (behind `spawn_thread`)
- [ ] TCP server API (`net.listen`, accept loop as async tasks)

## 2.0 — Ecosystem

- [ ] Self-hosted compiler bootstrap (Farx in Farx)
- [ ] LLVM backend experiment (optional, native binaries)
- [ ] WASM target: run Farx modules in the browser
- [ ] `farx doc` — documentation generator from `///` comments
- [ ] Package registry (git-based index) with `farx pkg publish`
- [ ] LSP server: completions, go-to-definition, hover types
- [ ] `farx test` runner with discovery and filtering

## Engineering

- [ ] Fuzzing the parser with random inputs (OSS-Fuzz style harness)
- [ ] Valgrind/ASAN clean runs in CI (beyond the leak pass)
- [ ] 64-bit bytecode operands behind a build flag for huge functions
- [ ] Better error messages: "did you mean" suggestions from edit distance
