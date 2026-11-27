# Farx Standard Library

Farx ships three layers of library:

1. **Built-ins** — always available, no import needed
2. **Native modules** — implemented in C inside the VM binary
3. **Farx modules** — written in Farx, embedded into the binary at build time

## 1. Built-in functions

| Function | Signature | Notes |
|---|---|---|
| `print` | `(...)` | space-separated args + newline |
| `str` | `(Any) -> String` | human-readable conversion |
| `int` | `(Any) -> Int` | parses strings, truncates floats |
| `float` | `(Any) -> Float` | |
| `len` | `(Any) -> Int` | arrays, strings, maps, ranges |
| `type_of` | `(Any) -> String` | `"Int"`, `"Array"`, class names, ... |
| `assert` | `(Bool, [String])` | throws on false |
| `panic` | `(String)` | throws immediately |
| `spawn` | `(Fn | Future) -> Future` | schedules a task |

## 2. Builtin methods

**Array<T>:** `len is_empty push pop insert remove_at index_of contains
join slice reverse sort clear first last clone`

**String:** `len is_empty upper lower trim split contains starts_with
ends_with replace substring index_of char_at to_int to_float repeat chars`

**Map<K,V>:** `len is_empty keys values contains get get_or remove clear
merge` — iteration order = insertion order.

**Range:** `contains to_array`

## 3. Native modules

### `math`
`sqrt pow floor ceil abs absi min max mini maxi sin cos tan log log2 log10
round pi e random`

### `fs`
`read_file write_file append_file exists is_dir list_dir mkdir remove
rename file_size cwd` — relative paths resolve against the process cwd.

### `sys`
`args` (CLI arguments after the script), `env`, `set_env`, `platform`
(`linux` / `macos` / `windows` / `android`), `exit`.

### `time`
`now_ms now monotonic_ms` — plus **async** `sleep(ms)` returning a
`Future<Void>`.

### `json`
`encode(Any) -> String` and `decode(String) -> Any`.
JSON objects become `Map<String, Any>`, arrays `Array<Any>`, integral
numbers `Int`, everything else `Float` / `String` / `Bool` / `nil`.

### `http` (async)
```rust
import http
let res = await http.get(url)          // res.status: Int, res.body: String
let res = await http.post(url, body)
```

### `net` (async)
```rust
import net
let sock = await net.tcp_connect("example.com", 80)
let n = await sock.write(data)
let data = await sock.read(4096)       // up to 4096 bytes
sock.close()
```

## 4. Farx modules (embedded)

### `collections`
`map filter reduce sum zip unique chunk range_array` — the functional
workhorses.

```rust
import collections
let squares = collections.map([1, 2, 3], x => x * x)   // [1, 4, 9]
```

### `strings`
`title_case is_blank repeat_join truncate lines pad_left pad_right`

### `html`
Tag builders with attribute escaping: `tag h1 h2 p li ul link html_page`.
Produces safe HTML for reports and small apps.

### `json2` helpers, `fmtstr`
`format("{0} likes {1}", args)` — positional formatting over `Array<Any>`.

### `test`
A minimal assertion framework: `suite assert_eq assert_true assert_throws
summary` — used by the repository's own test suite.
