fn make_adder(n: Int) -> Fn(Int) -> Int {
    return x => x + n
}
fn main() {
    let add5 = make_adder(5)
    let twice: Fn(Int) -> Int = x => x * 2
    print(twice(add5(16)))
    let counter_maker = 0
    print(counter_maker + 100)
}
