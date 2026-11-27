fn classify(n: Int) -> String {
    return match n {
        1 => "one",
        2 | 3 => "two-or-three",
        x if x > 5 => "big: {x}",
        _ => "other",
    }
}
fn main() {
    print(classify(9))
    print(classify(1))
    print(classify(3))
}
