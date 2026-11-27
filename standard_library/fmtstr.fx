/*
 * Farx standard library - fmtstr.fx
 * Python-style positional formatting: format("{0} likes {1}", ...)
 */

fn format(fmt: String, args: Array<Any>) -> String {
    let out = ""
    let i = 0
    let n = fmt.len()
    while i < n {
        let c = fmt.char_at(i)
        if c == "{" {
            /* find the closing brace */
            let j = i + 1
            let num = ""
            while j < n && fmt.char_at(j) != "}" {
                num = num + fmt.char_at(j)
                j += 1
            }
            let idx = int(num)
            if idx >= 0 && idx < args.len() {
                out = out + str(args[idx])
            } else {
                out = out + "{" + num + "}"
            }
            i = j + 1
        } else {
            out = out + c
            i += 1
        }
    }
    return out
}
