# The Farx CLI and Developer Tools

Everything ships in a single `farx` binary.

## `farx run`

```sh
farx run app.fx [args...] [--tokens --ast --ir --bc --no-opt --gc-stats]
```

Compiles and executes. Arguments after the file are available through
`sys.args()`. The debug flags dump each pipeline stage — great for
learning how the compiler works:

```sh
farx run --ast hello.fx     # pretty-printed AST
farx run --ir hello.fx      # intermediate representation
farx run --bc hello.fx      # bytecode disassembly
```

## `farx build` / `farx exec`

```sh
farx build app.fx -o app.fxm
farx exec app.fxm
```

`.fxm` files are checked with a magic header + version and can be
distributed without sources.

## `farx repl`

Interactive shell. Multi-line input is supported (the buffer continues
until braces balance). Commands: `.help`, `.exit`, `.reset`.

Note: each submitted chunk is compiled as a fresh module — define and
use functions in one chunk, or use `print` to observe values.

## `farx fmt`

```sh
farx fmt src/*.fx           # format in place
farx fmt --check src/*.fx   # non-zero exit if unformatted
```

2-space indent, normalized quotes/spacing/blank lines. The repository's
CI runs `fmt --check` over `examples/`.

## `farx lint`

```sh
farx lint src/*.fx          # warnings to stderr
farx lint --strict src/*    # warnings become failures
```

Rules: `naming` (camelCase locals/functions, PascalCase types),
`empty-catch`, and structural checks over the AST. It is a linter, not a
replacement for the type checker — every program is fully type-checked
during compilation anyway.

## `farx pkg`

```sh
farx pkg init myapp         # farx.toml + main.fx
farx pkg add util=../util   # path dependency
farx pkg add netlib=https://github.com/user/netlib.git
farx pkg install            # fetch into farx_modules/
farx pkg list
farx pkg run                # runs the entry with packages on the path
```

See [packaging](06-packaging.md) for the manifest format.

## Exit codes

| Code | Meaning |
|---|---|
| 0 | success |
| 1 | usage error / compile error |
| 70 | uncaught Farx error (runtime), with stack trace |
