import collections
fn fact(n: Int) -> Int {
    if n <= 1 {
        return 1
    }
    return n * fact(n - 1)
}
fn main() {
    print(fact(5))
    let squares = collections.map([1, 2, 3, 4], x => x * x)
    print("squares: {squares.join(" ")}")
}
