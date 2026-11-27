# Testing & Benchmarks

Farx is tested at every level of the pipeline.

## Layout

```
tests/
├── scripts/
│   ├── run_tests.sh        # integration + compiler-error suites
│   └── run_benchmarks.sh   # performance harness
├── integration/
│   ├── *.fx                # behavior tests (stdout compared to *.expected)
│   └── compile_errors/     # programs that MUST fail to compile,
│                           #   with the expected message substring
└── benchmarks/             # fib, loops, strings, objects
```

## Running

```sh
make test     # or: ./tests/scripts/run_tests.sh
make bench    # or: ./tests/scripts/run_benchmarks.sh
```

The runner prints `passed: N, failed: 0` and exits non-zero on any
failure — suitable for CI.

## Writing integration tests

1. Add `tests/integration/my_feature.fx` that prints deterministic output.
2. Add `tests/integration/my_feature.expected` with the exact stdout.
3. Run `make test`.

For compile-error coverage, put the program in
`tests/integration/compile_errors/name.fx` and the expected error
substring (checked with grep) in `name.expected`.

## What the suites cover

- arithmetic, strings, arrays, ranges
- classes, inheritance, structs
- closures (upvalues), generics, lambda inference
- pattern matching (literals, or-patterns, guards)
- try/catch/finally semantics
- async/await with timers
- stdlib modules (collections, json) and builtin methods
- compile errors: unknown identifiers, type mismatches, arity errors,
  const assignment

## Benchmarks

| Benchmark | Workload | What it measures |
|---|---|---|
| `fib.fx` | recursive fib(28) | call overhead, integer math |
| `loops.fx` | 20M-iteration loop | interpreter dispatch speed |
| `strings.fx` | 100k string builds | allocation + concatenation |
| `objects.fx` | 200k instances | object model + GC pressure |

Numbers vary by machine; on a mid-range x86-64 laptop expect roughly
160 ms / 0.9 s / 70 ms / 120 ms respectively (Farx 1.0, gcc -O2).
