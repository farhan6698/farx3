fn main() {
    let a = [1, 2, 3]
    print(a.join(","))
    print(a.len() + a[2])
    let total = 0
    for n in a {
        total += n
    }
    print("sum: {total}")
}
