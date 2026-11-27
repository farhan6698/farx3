/*
 * Farx standard library - collections.fx
 * Functional helpers over arrays, written in Farx itself.
 */

fn map<T, U>(arr: Array<T>, f: Fn(T) -> U) -> Array<U> {
    let out: Array<U> = []
    for item in arr {
        out.push(f(item))
    }
    return out
}

fn filter<T>(arr: Array<T>, pred: Fn(T) -> Bool) -> Array<T> {
    let out: Array<T> = []
    for item in arr {
        if pred(item) {
            out.push(item)
        }
    }
    return out
}

fn reduce<T, U>(arr: Array<T>, init: U, f: Fn(U, T) -> U) -> U {
    let acc = init
    for item in arr {
        acc = f(acc, item)
    }
    return acc
}

fn sum(arr: Array<Int>) -> Int {
    let total = 0
    for n in arr {
        total += n
    }
    return total
}

fn zip<A, B>(a: Array<A>, b: Array<B>) -> Array<Array<Any>> {
    let out: Array<Array<Any>> = []
    let n = a.len()
    if b.len() < n {
        n = b.len()
    }
    for i in 0..n {
        out.push([a[i], b[i]])
    }
    return out
}

fn unique<T>(arr: Array<T>) -> Array<T> {
    let out: Array<T> = []
    for item in arr {
        if !out.contains(item) {
            out.push(item)
        }
    }
    return out
}

fn chunk<T>(arr: Array<T>, size: Int) -> Array<Array<T>> {
    let out: Array<Array<T>> = []
    let cur: Array<T> = []
    for item in arr {
        cur.push(item)
        if cur.len() >= size {
            out.push(cur)
            cur = []
        }
    }
    if cur.len() > 0 {
        out.push(cur)
    }
    return out
}

fn range_array(lo: Int, hi: Int) -> Array<Int> {
    let out: Array<Int> = []
    for i in lo..hi {
        out.push(i)
    }
    return out
}
