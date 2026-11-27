import time
// Integer loop: 20 million iterations of arithmetic and comparison.
fn main() {
    let start = time.monotonic_ms()
    let sum = 0
    for i in 0..20000000 {
        sum += i % 7
    }
    let elapsed = time.monotonic_ms() - start
    print("sum = {sum}")
    print("elapsed: {elapsed} ms")
}
