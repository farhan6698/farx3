// Async HTTP with the event loop.
import http
import time

async fn fetch_title(url: String) -> String {
    let started = time.monotonic_ms()
    let res = await http.get(url)
    let elapsed = time.monotonic_ms() - started
    return "status={res.status} bytes={res.body.len()} in {elapsed}ms"
}

async fn main() {
    print("fetching example.com ...")
    print(await fetch_title("http://example.com/"))
}
