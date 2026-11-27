import time
// String building: 100k concatenations plus array growth.
fn main() {
    let start = time.monotonic_ms()
    let parts: Array<String> = []
    for i in 0..100000 {
        parts.push("item-{i}")
    }
    let joined = parts.join(",")
    let elapsed = time.monotonic_ms() - start
    print("length: {joined.len()}")
    print("elapsed: {elapsed} ms")
}
