/*
 * Farx standard library - html.fx
 * Fluent HTML builders: does the job of HTML templates natively.
 */

fn esc(s: String) -> String {
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")
        .replace("\"", "&quot;")
}

fn tag(name: String, attrs: Map<String, String>, content: String) -> String {
    let out = "<" + name
    for k in attrs.keys() {
        out = out + " " + k + "=\"" + esc(attrs[k]) + "\""
    }
    out = out + ">" + content + "</" + name + ">"
    return out
}

fn attrs1(k: String, v: String) -> Map<String, String> {
    let m: Map<String, String> = ["k": v]
    m["k"] = v
    return m
}

fn h1(text: String) -> String {
    return tag("h1", [:], esc(text))
}

fn h2(text: String) -> String {
    return tag("h2", [:], esc(text))
}

fn p(text: String) -> String {
    return tag("p", [:], esc(text))
}

fn li(text: String) -> String {
    return tag("li", [:], esc(text))
}

fn ul(items: Array<String>) -> String {
    let inner: Array<String> = []
    for it in items {
        inner.push(li(it))
    }
    return tag("ul", [:], inner.join(""))
}

fn link(href: String, text: String) -> String {
    return tag("a", ["href": href], esc(text))
}

fn html_page(title: String, body: String) -> String {
    return "<!DOCTYPE html>\n<html>\n<head>\n  <meta charset=\"utf-8\">\n  <title>" + esc(title) + "</title>\n</head>\n<body>\n" + body + "\n</body>\n</html>\n"
}
