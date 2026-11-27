import time
async fn worker(name: String, ms: Int) -> String {
    await time.sleep(ms)
    return "done: " + name
}
async fn main() {
    print("start")
    print(await worker("fast", 10))
    let slow = worker("slow", 30)
    print(await slow)
    print("end")
}
