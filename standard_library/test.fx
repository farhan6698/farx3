/*
 * Farx standard library - test.fx
 * A tiny assertion framework for Farx test suites.
 */

private let passed = 0
private let failed = 0
private let current_suite = ""

fn suite(name: String) {
    current_suite = name
    print("--- suite: {name} ---")
}

fn assert_eq<T>(a: T, b: T) {
    if a == b {
        passed += 1
    } else {
        failed += 1
        print("FAIL [{current_suite}] expected {b}, got {a}")
    }
}

fn assert_true(cond: Bool, msg: String) {
    if cond {
        passed += 1
    } else {
        failed += 1
        print("FAIL [{current_suite}] {msg}")
    }
}

fn assert_throws(f: Fn() -> Void, msg: String) {
    try {
        f()
        failed += 1
        print("FAIL [{current_suite}] expected throw: {msg}")
    } catch e {
        passed += 1
    }
}

fn summary() {
    print("passed: {passed}, failed: {failed}")
    if failed > 0 {
        throw "test suite failed: {failed} failure(s)"
    }
}
