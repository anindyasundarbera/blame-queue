#!/bin/sh
# Compare `blame replay` output with the checked-in golden files.
# Run with UPDATE=1 to rewrite them after an intended change.
set -eu
bin=$1
dir=$(dirname "$0")
fail=0
check() {
    name=$1; shift
    out=$("$bin" "$@")
    if [ "${UPDATE:-0}" = 1 ]; then
        printf '%s\n' "$out" > "$dir/golden/$name"
    elif ! printf '%s\n' "$out" | diff -u "$dir/golden/$name" -; then
        echo "golden mismatch: $name"; fail=1
    fi
}
check pi_off_why.txt       "$dir/traces/inversion_pi_off.bqt" why ctrl --last-miss
check pi_off_why.json      "$dir/traces/inversion_pi_off.bqt" why ctrl --last-miss --json
check pi_off_stats.txt     "$dir/traces/inversion_pi_off.bqt" stats ctrl --window 1000000,1452000
check pi_on_why.txt        "$dir/traces/inversion_pi_on.bqt"  why ctrl --last-miss
check pi_on_cycle2.txt     "$dir/traces/inversion_pi_on.bqt"  why ctrl --window 1000000,1112000
check pi_on_stats.txt      "$dir/traces/inversion_pi_on.bqt"  stats ctrl --window 1000000,1112000
check kev_style_why.txt   "$dir/traces/inversion_kev_style.bqt" why ctrl --last-miss
check lossy_why.txt        "$dir/traces/inversion_lossy.bqt"  why ctrl --last-miss
[ $fail = 0 ] && echo "golden: all outputs match"
exit $fail
