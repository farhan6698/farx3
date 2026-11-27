# Getting started with Farx

## 1. Build

Farx needs only a C compiler and make — no external libraries.

```sh
git clone https://github.com/farhan6698/farx.git
cd farx
make          # produces ./farx
make install  # optional: installs to /usr/local/bin
```

Toolchains verified: gcc 8+, clang 10+. On Windows use MSYS2
(`pacman -S mingw-w64-x86_64-gcc make`). On Android use Termux
(`pkg install clang make`).

## 2. Run your first program

Create `hello.fx`:

```rust
fn main() {
    print("Hello from Farx!")
}
```

```sh
farx run hello.fx
```

## 3. Explore the REPL

```sh
farx repl
```

```
>>> print("hi {40 + 2}")
hi 42
>>> .exit
```

## 4. Compile to bytecode

```sh
farx build hello.fx          # writes hello.fxm
farx exec hello.fxm          # runs without recompiling
```

`.fxm` is a stable, versioned container for compiled modules
(see compiler-internals.md for the format).

## 5. Next steps

- Take the [language tour](02-language-tour.md)
- Browse [examples/](../examples/)
- Read the [CLI guide](05-cli-and-tools.md)
