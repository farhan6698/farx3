import time
// Objects and GC pressure: 200k allocations.
class Particle {
    let x: Float
    let y: Float
    fn init(x: Float, y: Float) {
        self.x = x
        self.y = y
    }
    fn dist2() -> Float {
        return self.x * self.x + self.y * self.y
    }
}

fn main() {
    let start = time.monotonic_ms()
    let total: Float = 0
    for i in 0..200000 {
        let p = new Particle(i * 0.5, i * 0.25)
        total += p.dist2()
    }
    let elapsed = time.monotonic_ms() - start
    print("total = {total}")
    print("elapsed: {elapsed} ms")
}
