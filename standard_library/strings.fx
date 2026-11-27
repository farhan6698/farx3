/*
 * Farx standard library - strings.fx
 * String helpers written in Farx.
 */

fn title_case(s: String) -> String {
    let words = s.split(" ")
    let out: Array<String> = []
    for w in words {
        if w.len() > 0 {
            let first = w.char_at(0).upper()
            let rest = w.substring(1, w.len())
            out.push(first + rest)
        } else {
            out.push(w)
        }
    }
    return out.join(" ")
}

fn is_blank(s: String) -> Bool {
    return s.trim().len() == 0
}

fn repeat_join(s: String, times: Int, sep: String) -> String {
    let parts: Array<String> = []
    for i in 0..times {
        parts.push(s)
    }
    return parts.join(sep)
}

fn truncate(s: String, max_len: Int) -> String {
    if s.len() <= max_len {
        return s
    }
    return s.substring(0, max_len - 1) + "…"
}

fn lines(s: String) -> Array<String> {
    return s.split("\n")
}

fn pad_left(s: String, width: Int) -> String {
    let pad = width - s.len()
    if pad <= 0 {
        return s
    }
    let spaces = " ".repeat(pad)
    return spaces + s
}

fn pad_right(s: String, width: Int) -> String {
    let pad = width - s.len()
    if pad <= 0 {
        return s
    }
    let spaces = " ".repeat(pad)
    return s + spaces
}
