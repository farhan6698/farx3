#!/bin/bash
# Farx performance benchmarks.
cd "$(dirname "$0")/../.."
FARX=./farx

echo "== Farx benchmarks =="
for bench in tests/benchmarks/*.fx; do
    name=$(basename "$bench" .fx)
    start=$(date +%s%N)
    $FARX run "$bench" > /dev/null
    end=$(date +%s%N)
    ms=$(( (end - start) / 1000000 ))
    printf "%-22s %6d ms\n" "$name" "$ms"
done
