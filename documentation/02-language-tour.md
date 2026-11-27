# The Farx Language Tour

A guided walk through every major feature of Farx, with runnable snippets.

## Variables and constants

`let` declares a mutable binding, `const` an immutable one. Types are
static: annotate them or let the checker infer them.

```rust
let count = 5                 // inferred Int
let name: String = "Farx"     // annotated
const PI: Float = 3.14159     // constant — reassignment is a compile error
count += 1                    // fine
PI = 0                        // error: cannot assign to constant
```

## Types

Built-ins: `Int` (64-bit), `Float` (64-bit), `String` (UTF-8, immutable),
`Bool`, `Void`, `Array<T>`, `Map<K, V>`, `Range`, `Future<T>`, `Any`.

- `Int` widens to `Float` implicitly; nothing else widens silently.
- Heterogeneous map literals become `Map<String, Any>`.
- `Any` accepts any value; using an `Any` requires a cast (`as`).

## Operators

Arithmetic `+ - * / % **`, comparison `== != < > <= >=`, logical
`&& || !` (also spelled `and or not`), bitwise `& | ^ ~ << >>`,
compound assignment `+= -= *= /= %= &= |= ^= <<= >>=`,
ranges `..` (exclusive) and `..=` (inclusive), type tests `is`,
casts `as`.

## Functions

```rust
fn add(a: Int, b: Int) -> Int {
    return a + b
}
```

- Parameter annotations are required; return types are optional (inferred
  from the body) but recommended on public APIs.
- Functions are first-class values: `let f: Fn(Int, Int) -> Int = add`.
- Nested `fn` declarations capture their enclosing locals as closures.

## Lambdas

```rust
let double: Fn(Int) -> Int = x => x * 2
let add: Fn(Int, Int) -> Int = (a, b) => a + b
```

When a lambda flows into a context that expects a `Fn(...)` type (a call
argument, a typed `let`, a return), its parameter types are inferred —
otherwise annotate them.

## Control flow

```rust
if x > 0 { print("pos") } else if x == 0 { print("zero") } else { print("neg") }

while done() { step() }

loop { ... }        // infinite; break / continue

for x in [1, 2, 3] { print(x) }
for i in 0..10 { }   // exclusive
for i in 1..=10 { }  // inclusive
for c in "héllo" { } // UTF-8 characters
```

`if` is also an expression: `let max = if a > b { a } else { b }`.

## Pattern matching

`match` is an expression. Arms support literals, or-patterns, bindings,
guards, `is`-type patterns and array patterns with rest.

```rust
let label = match value {
    0 => "zero",
    1 | 2 | 3 => "small",
    n if n < 0 => "negative",
    is Int => "some integer",
    _ => "other",
}

match pair {
    [first, ..rest] => print(first),
    _ => print("empty"),
}
```

## Strings

UTF-8, immutable, with interpolation `{expr}` — escape braces with `\{`
or `{{`.

```rust
let user = "Ada"
print("Hello {user}, {1 + 1} == 2")
print(s.upper(), s.split(","), s.replace("a", "b"), s.to_int())
```

## Arrays and maps

```rust
let a = [1, 2, 3]
a.push(4); a.len(); a.contains(2); a.sort(); a.slice(1, 3)
let m = ["name": "Ada", "year": 1815]
m["year"]; m.get_or("nope", 0); m.keys(); m.remove("name")
```

Maps preserve insertion order. Missing-key indexing throws;
use `get_or` for safe access.

## Classes

Reference types with single inheritance, `init` constructors and `self`.

```rust
class Animal {
    let name: String
    let sound: String = "..."

    fn init(name: String) {
        self.name = name
    }
    fn speak() -> String {
        return self.name + " says " + self.sound
    }
}
```

- Fields need a default value or an `init` that assigns them (checked at
  compile time).
- `class Dog extends Animal { ... super.init(...) ... }` — the compiler
  verifies `super` calls.

## Structs

Value types — copied on assignment and pass-by-value, no methods.

```rust
struct Point {
    let x: Int
    let y: Int
}
let p = Point(3, 4)
```

## Generics

Compile-time checked, erased at runtime.

```rust
fn map<T, U>(items: Array<T>, f: Fn(T) -> U) -> Array<U> {
    let out: Array<U> = []
    for it in items { out.push(f(it)) }
    return out
}
```

## Errors

`throw` any value (strings are the common case); `catch` binds the value,
optionally filtered by an `Error` subtype; `finally` always runs, even on
`return`, `break` or `continue`.

```rust
try {
    risky()
} catch e: NetworkError {
    print("network: {e.message}")
} catch e {
    print("other: {e}")
} finally {
    cleanup()
}
```

Uncaught errors print a message plus a stack trace and exit with code 70.

## Modules

```rust
import math                  // namespaced: math.sqrt(2)
from fs import read_file     // direct binding
```

Each `.fx` file is a module; top-level declarations are public unless
`private`. See [packaging](06-packaging.md) for `farx.toml` projects.

## Async / await

`async fn` returns a `Future<T>`; `await` suspends the current task and
lets the event loop run others. `spawn` schedules a function as a task.

```rust
import time

async fn worker(name: String, ms: Int) -> String {
    await time.sleep(ms)
    return "done: " + name
}

async fn main() {
    let a = spawn(worker("A", 50))
    let b = worker("B", 30)
    print(await b)   // done: B
    print(await a)   // done: A
}
```

Async HTTP and TCP live in the `http` and `net` native modules.

## Casting and type tests

```rust
let n = int("42")
let f = 3.5 as Int          // 3 (truncates)
if v is Dog { print("woof") }
let d = v as Dog            // runtime-checked downcast
```
