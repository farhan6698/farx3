<div align="center">

# Farx

**A modern, memory-safe, statically-typed programming language with a
self-contained bytecode VM — written in pure C, zero dependencies.**

`Farx` combines the readability of Python, the structure of Swift/Kotlin,
the portability of Lua and the systems foundation of C — in one small,
fast, cross-platform toolchain.

![CI](https://github.com/farhan6698/farx/actions/workflows/ci.yml/badge.svg)
![License](https://img.shields.io/badge/license-MIT-blue.svg)
![Version](https://img.shields.io/badge/version-1.0.0-green.svg)

</div>

---

## Why Farx?

| Goal | How Farx delivers it |
|---|---|
| **Readable** | Python-like syntax, no semicolons, string interpolation, `match` expressions |
| **Safe** | Strong static typing with inference, no null pointers, bounds-checked arrays |
| **Fast** | Register bytecode VM, constant folding, jump threading, mark-sweep GC |
| **Modern** | async/await with an event loop, closures, generics, pattern matching |
| **Portable** | One `farx` binary; builds on Linux, macOS, Windows (MSYS2) and **Android (Termux / APK)** |
| **Complete** | REPL, package manager, formatter, linter, VS Code extension, bytecode format |

## Quick start

```sh
# build (gcc or clang, no dependencies)
make

# run a program
./farx run examples/hello.fx

# start the REPL
./farx repl
```

Your first program:

```rust
fn main() {
    let name: String = "Farx"
    let version: Float = 1.0

    print("Welcome to " + name)

    if version >= 1.0 {
        print("Language is ready!")
    }
}
```

String interpolation, classes, closures, pattern matching — all built in:

```rust
class Animal {
    let name: String
    let sound: String

    fn init(name: String, sound: String) {
        self.name = name
        self.sound = sound
    }

    fn speak() -> String {
        return self.sound + "! I am " + self.name
    }
}

let cat = new Animal("Cat", "Meow")
print(cat.speak())              // Meow! I am Cat

let double: Fn(Int) -> Int = x => x * 2
print("double 21 = {double(21)}")   // double 21 = 42

let v = 7
match v {
    1 => print("one"),
    2 | 3 => print("two or three"),
    n if n > 5 => print("big: {n}"),
    _ => print("other"),
}
```

Async/await with a real event loop (timers, non-blocking sockets, HTTP):

```rust
import http
import time

async fn main() {
    let res = await http.get("http://example.com/")
    print("status: {res.status}, bytes: {res.body.len()}")
    await time.sleep(100)
}
```

## Feature highlights

- **Static typing with inference** — `let x = 5` is `Int`; annotate when you care
- **Generics** — `fn map<T, U>(a: Array<T>, f: Fn(T) -> U) -> Array<U>`
- **Classes & structs** — reference types with inheritance and `super`; value-type records
- **Pattern matching** — literals, or-patterns, bindings, guards, array patterns with rest
- **Closures with upvalues** — captured variables live as long as the closure does
- **Exceptions** — `throw` / `try` / `catch e: ErrorType` / `finally`
- **async/await** — single-threaded event loop with timers and async HTTP/TCP
- **Modules & packages** — `import math`, `from fs import read_file`, `farx.toml`
- **String interpolation** — `"{name} has {count} items"`
- **Rich builtins** — arrays, maps (insertion-ordered), UTF-8 strings, JSON, filesystem

## Performance

Register-based bytecode VM with an optimizing middle end
(constant folding, jump threading, dead-op elimination) and a
mark-sweep garbage collector. On a typical laptop:

| Benchmark | Work | Time |
|---|---|---|
| `fib` | recursive fib(28), ~630k calls | ~160 ms |
| `loops` | 20M iterations | ~0.9 s |
| `objects` | 200k allocations + GC pressure | ~120 ms |
| `strings` | 100k string builds | ~70 ms |

Run them yourself: `make bench`

## Toolchain

```
farx run <file.fx>        compile & execute
farx build <file.fx>      emit .fxm bytecode
farx exec <file.fxm>      run precompiled bytecode
farx repl                 interactive shell
farx fmt <files...>       formatter (--check to verify)
farx lint <files...>      static analysis (--strict)
farx pkg init|add|install|list|run    package manager
```

Debug any stage: `farx run --tokens|--ast|--ir|--bc|--no-opt|--gc-stats file.fx`

## Android

Farx runs on your phone two ways:

1. **APK app** — a full mobile IDE (editor + console) built by GitHub
   Actions; download `farx-mobile.apk` from
   [Releases](https://github.com/farhan6698/farx/releases).
2. **Termux** — `pkg install git clang make && git clone ... && make`

See [documentation/08-android-and-termux.md](documentation/08-android-and-termux.md).

## Editor support

Syntax highlighting, snippets and language configuration for VS Code:
see [tools/vscode-extension/README.md](tools/vscode-extension/README.md).

## Repository layout

```
lexer/            tokenizer
parser/           recursive-descent + Pratt expression parser
ast/              AST nodes + dumper
semantic/         symbol resolution & static type checker
ir/               IR builder + optimizer
codegen/          IR -> register bytecode
compiler/         pipeline driver, bytecode (de)serialization, embedded stdlib
runtime/          VM, GC, event-loop scheduler, natives, HTTP/TCP
standard_library/ stdlib modules written in Farx (embedded into the binary)
tools/            REPL, formatter, linter, package manager
editors/vscode/   VS Code extension
android/          Android app project (APK via CI)
tests/            integration tests, compile-error tests, benchmarks
examples/         runnable example programs
documentation/    language reference, internals, guides
.github/          CI + release + Android APK workflows
```

## Documentation

| Document | Contents |
|---|---|
| [Language tour](documentation/02-language-tour.md) | guided walk through every feature |
| [Language reference](documentation/03-language-reference.md) | formal syntax & semantics |
| [Standard library](documentation/04-standard-library.md) | builtin + native + Farx modules |
| [CLI & tools](documentation/05-cli-and-tools.md) | run/build/repl/fmt/lint/pkg |
| [Packaging](documentation/06-packaging.md) | farx.toml, dependencies |
| [Compiler internals](documentation/07-compiler-internals.md) | pipeline & bytecode format |
| [Android & Termux](documentation/08-android-and-termux.md) | mobile builds |
| [Testing & benchmarks](documentation/09-testing-and-benchmarks.md) | test suite layout |

## Testing

```sh
make test     # integration + compile-error suites
make bench    # performance benchmarks
```

## Roadmap

See [documentation/10-roadmap.md](documentation/10-roadmap.md) — highlights:
traits/interfaces, operator overloading, `Optional<T>`, native extension
API, self-hosted compiler, LLVM backend experiment.

## License

MIT — see [LICENSE](LICENSE). © 2026 The Farx Authors.
