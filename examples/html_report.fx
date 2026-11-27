// Generate an HTML report and write it to a file (does the job of
// HTML templates natively).
import fs
import html

fn main() {
    let items = ["design the lexer", "write the VM", "ship the APK"]
    let body = html.h1("Farx Roadmap") + html.ul(items)
    let page = html.html_page("Farx Report", body)
    fs.write_file("report.html", page)
    print(fs.read_file("report.html").substring(0, 60) + "...")
}
