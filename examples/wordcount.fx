// Maps, string methods and closures.
fn main() {
    let text = "the quick brown fox the lazy dog the end"
    let counts: Map<String, Int> = [:]
    for word in text.split(" ") {
        counts[word] = counts.get_or(word, 0) + 1
    }
    for key in counts.keys() {
        print("{key}: {counts[key]}")
    }
}
