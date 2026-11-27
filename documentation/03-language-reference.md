# Farx Language Reference

This document specifies Farx 1.0 normatively. The implementation lives in
`parser/` and `semantic/` and is the source of truth for edge cases.

## 1. Lexical structure

**Comments:** `//` line comments and `/* */` block comments (non-nesting).

**Identifiers:** `[A-Za-z_][A-Za-z0-9_]*`. Keywords:

```
fn let const if else while for in loop break continue return match
struct class extends new self super import from as is async await spawn
throw try catch finally private true false nil and or not
```

**Literals:** integers (`123`, hex `0x1F`), floats (`1.5`, `1e3`),
strings with escapes `\n \t \r \\ \" \0 \{ \}`, interpolation `{expr}`.
Strings have no terminator sensitivity issues: interpolation holes may
contain nested strings and braces.

**Line sensitivity:** a binary operator must sit on the same line as its
left operand unless inside parentheses/brackets. This makes semicolon-free
code unambiguous; semicolons are accepted but never required.

## 2. Grammar (informal)

```
program        := (import | decl | stmt)*
decl           := ["private"] ["async"] (fn_decl | let_decl | class_decl | struct_decl)
import         := "import" IDENT | "from" IDENT "import" IDENT ("," IDENT)*
fn_decl        := "fn" IDENT [generics] "(" params ")" ["->" type] block
params         := param ("," param)*        param := IDENT [":" type]
generics       := "<" IDENT ("," IDENT)* ">"
class_decl     := "class" IDENT ["extends" IDENT] "{" member* "}"
member         := ["private"] ("let"|"const") IDENT [":" type] ["=" expr]
                | ["async"] "fn" fn_rest
struct_decl    := "struct" IDENT "{" field* "}"
let_decl       := ("let"|"const") IDENT [":" type] "=" expr      // initializer required
stmt           := if | while | loop | for | break | continue | return
                | throw | try | match_expr | block | let_decl | expr
if             := "if" expr block ("else" (if | block))?
for            := "for" IDENT "in" expr block
try            := "try" block catch* ["finally" block]
catch          := "catch" [IDENT] [":" type] block
expr           := assignment
assignment     := logical_or (("="|"+="|...) assignment)?
logical_or     := logical_and ("||" logical_and)*
...
unary          := ("-"|"!"|"~"|"not"|"await") unary | postfix
postfix        := primary ("." IDENT | "(" args ")" | "[" expr "]")*
primary        := INT | FLOAT | STRING | "true" | "false" | "nil" | IDENT
                | "(" (lambda_params "=>")? expr ")" | array | map
                | "if" expr block "else" block | "match" expr "{" arms "}"
                | "new" IDENT ["(" args ")"] | "self" | "super" "." IDENT "(" args ")"
lambda         := params "=>" (expr | block)
```

Statements are newline-terminated (see line sensitivity above).

## 3. Types

| Type | Meaning |
|---|---|
| `Int` / `Float` | 64-bit signed / IEEE double |
| `String` | immutable UTF-8 |
| `Bool`, `Void` | truth values / no value |
| `Array<T>` | growable, bounds-checked |
| `Map<K, V>` | hash map, insertion-ordered, string keys in literals |
| `Range` | `lo..hi` or `lo..=hi`, iterable |
| `Future<T>` | value of an async computation |
| `Fn(A, B) -> R` | function values and lambdas |
| `Any` | dynamic escape hatch; requires `as` to narrow |

**Subtyping:** `Int → Float` widening on assignment/arguments; classes
are assignable to ancestors. Everything else is invariant.

**Generics:** function-level only in 1.0 (`fn f<T>(...)`). Type variables
are bound at call sites from argument types; unbound variables that
appear in the signature are an error ("could not infer generic 'T'").

## 4. Semantics

- **Initialization:** every local/global `let` requires an initializer.
  Class fields need defaults or an `init` that assigns each of them.
- **Constants:** `const` bindings and `const` fields reject assignment.
- **Scoping:** block-scoped; shadowing is allowed across scopes, rejected
  within one scope.
- **Truthiness:** only `Bool` participates in conditions (strict).
- **Integer division** truncates; division or modulo by zero throws.
- **`+`** accepts number/number, string/string (concat), array/array
  (concat); mixing numbers widens to `Float`.
- **Ranges** are `Int`-only in 1.0.
- **Async:** calling an `async fn` immediately schedules its task and
  returns `Future<T>`; `await` yields the task until resolution. The
  scheduler runs ready tasks, timers and I/O until all tasks finish;
  unresolved futures with no pending work are a deadlock error.
- **Exceptions:** `throw` wraps non-object values as strings. Unwinding
  finds the nearest `catch` (typed catches test `is`) or runs `finally`
  handlers on the way out (including across `return`/`break`/`continue`).
- **Memory:** all values are VM-managed; no pointers, no manual frees.
  The GC is tracing mark-sweep; arrays/strings are bounds/UTF-8 checked.

## 5. Program structure

The entry point is `fn main` (sync or async). Without `main`, top-level
statements run as a script. `private` hides a declaration from importers.

## 6. Known limitations (1.0)

- Closures created inside a `for` loop capture the loop variable by
  slot, not per-iteration.
- Class-level generics are not supported (functions only).
- Heterogeneous array literals widen to `Array<Any>`.
- No tuples, no `Optional<T>`, no operator overloading (see roadmap).
