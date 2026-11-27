fn risky() {
    throw "boom"
}
fn main() {
    try {
        risky()
    } catch e {
        print("caught: {e}")
    } finally {
        print("finally")
    }
    let r = 25 * 2
    print(r)
}
