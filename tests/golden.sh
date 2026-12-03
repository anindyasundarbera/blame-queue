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
check pi_off_perfetto.json "$dir/traces/inversion_pi_off.bqt" perfetto -
# The export must be valid JSON that trace viewers accept.
if command -v python3 >/dev/null 2>&1; then
    "$bin" "$dir/traces/inversion_lossy.bqt" perfetto - | python3 -c '
import json, sys
d = json.load(sys.stdin)
ev = d["traceEvents"]
assert any(e.get("cat") == "blame" for e in ev), "no blame events"
assert any(e.get("name") == "trace events lost" for e in ev), "no lost marker"
assert all(e["ph"] in "MXi" for e in ev)
' || { echo "perfetto export is not valid"; fail=1; }
fi
# CI gate: fails on a trace with a miss, passes on one without, and --allow works.
if "$bin" "$dir/traces/inversion_pi_off.bqt" check >/dev/null; then echo "check should fail on pi_off"; fail=1; fi
"$bin" "$dir/traces/inversion_pi_on.bqt" check >/dev/null || { echo "check should pass on pi_on"; fail=1; }
"$bin" "$dir/traces/inversion_pi_off.bqt" check --allow 1 >/dev/null || { echo "check --allow 1 should pass"; fail=1; }
junit=$(mktemp)
"$bin" "$dir/traces/inversion_pi_off.bqt" check --junit "$junit" >/dev/null || true
if command -v python3 >/dev/null 2>&1; then
    python3 -c '
import sys, xml.etree.ElementTree as ET
r = ET.parse(sys.argv[1]).getroot()
assert r.get("failures") == "1", r.attrib
f = r.find("testcase/failure")
assert f is not None and "culprit: hog" in f.text
' "$junit" || { echo "junit report is wrong"; fail=1; }
fi
rm -f "$junit"
check pi_off_check.txt "$dir/traces/inversion_pi_off.bqt" check --allow 1
[ $fail = 0 ] && echo "golden: all outputs match"
exit $fail
