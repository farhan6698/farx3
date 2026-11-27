#!/bin/bash
# Farx integration test runner.
# Each tests/integration/<name>.fx runs and its stdout is compared with
# tests/integration/<name>.expected. Compiler-error tests live in
# compile_errors/*.fx with *.expected containing an expected message
# substring; the program must fail to compile with that message.
cd "$(dirname "$0")/../.."
FARX=./farx
pass=0
fail=0

echo "== integration tests =="
for src in tests/integration/*.fx; do
    [ -e "$src" ] || continue
    exp="${src%.fx}.expected"
    [ -e "$exp" ] || continue
    actual=$($FARX run "$src" 2>/dev/null)
    status=$?
    if [ "$status" -eq 0 ] && [ "$actual" = "$(cat "$exp")" ]; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL: $src (exit $status)"
        diff <(printf '%s\n' "$actual") "$exp" | head -10
    fi
done

echo "== compiler error tests =="
for src in tests/integration/compile_errors/*.fx; do
    [ -e "$src" ] || continue
    exp="${src%.fx}.expected"
    [ -e "$exp" ] || continue
    out=$($FARX run "$src" 2>&1) && status=0 || status=$?
    if [ "$status" -ne 0 ] && printf '%s' "$out" | grep -qf "$exp"; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL: $src (exit $status)"
        echo "  output: $out"
    fi
done

echo
echo "passed: $pass, failed: $fail"
[ "$fail" -eq 0 ]
