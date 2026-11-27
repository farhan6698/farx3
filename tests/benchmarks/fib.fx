import time
// Recursive Fibonacci: exercises call overhead and integer math.
fn fib(n: Int) -> Int {
    if n < 2 {
        return n
    }
    return fib(n - 1) + fib(n - 2)
}

fn main() {
    let start = time.monotonic_ms()
    let result = fib(28)
    let elapsed = time.monotonic_ms() - start
    print("fib(28) = {result}")
    print("elapsed: {elapsed} ms")
}
