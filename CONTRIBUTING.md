# Contributing to Farx

Thank you for improving Farx!

## Development workflow

```sh
git clone https://github.com/farhan6698/farx.git && cd farx
make          # build
make test     # run the test suite
make bench    # benchmarks
```

## Code style

- C11, 4-space indent, `snake_case` functions and `Module_prefix` types.
- Every module owns its `.h`/`.c` pair under its stage directory.
- No external dependencies — the whole toolchain is C stdlib + POSIX.
- Diagnostics always carry `file:line:col`.

## Before opening a PR

1. `make test` passes (add integration tests for new behavior — see
   [testing docs](09-testing-and-benchmarks.md)).
2. `farx fmt --check examples/` passes if you touched examples or stdlib
   (run `python3 scripts/embed_stdlib.py` after editing
   `standard_library/*.fx` so the embedded copy updates).
3. New syntax? Update the language reference + tour.
4. New bytecode? Update the disassembler and bump nothing — the `.fxm`
   format version only changes for breaking encodings.

## Areas that need help

See the [roadmap](10-roadmap.md) — especially error-message quality,
LSP work and the generational GC.
