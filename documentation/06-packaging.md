# Packaging with farx.toml

A Farx package is a directory with a `farx.toml` manifest and at least
one entry file.

```toml
[package]
name = "myapp"
version = "0.1.0"
entry = "main.fx"

[dependencies]
util   = { path = "../util" }                                  # local path
netlib = { git = "https://github.com/user/netlib.git" }        # git repo
```

## Commands

```sh
farx pkg init myapp     # scaffold
farx pkg add util=../util
farx pkg install        # copies/clones deps into farx_modules/
farx pkg list           # show resolved manifest
farx pkg run            # run entry with farx_modules/ on the search path
```

## Module resolution

`import name` is resolved in this order:

1. **Native modules** — `fs sys time json http net math`
2. **Embedded stdlib** — `collections strings html test fmtstr`
3. **Already-loaded modules** — cache of this run
4. **`<dir of importing file>/name.fx`**
5. **`farx_modules/name.fx`** and search paths (`pipeline_add_search_path`)

Circular imports are detected and reported. Each module compiles once
per run; its exports are available to importers with full static typing.

## Publishing conventions

- Keep one package per repository, `farx.toml` at the root.
- Public API = top-level non-`private` declarations.
- `farx fmt --check .` should pass; `farx lint .` should be clean.
