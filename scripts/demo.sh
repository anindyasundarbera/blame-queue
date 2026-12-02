#!/bin/sh
# Blame-Queue demo. Run on the QNX 8.0 target as root, from the directory that
# holds the binaries:   ./demo.sh off    (priority inheritance off: misses)
#                       ./demo.sh on     (priority inheritance on: no misses)
PI=${1:-off}
SECS=${SECS:-5}
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=/tmp/blame-demo
mkdir -p $OUT
rm -f $OUT/trace.bqt $OUT/trace.kev $OUT/demo.log
touch $OUT/trace.bqt

slay -f blame-resmgr >/dev/null 2>&1
echo "== starting blame-resmgr (follows $OUT/trace.bqt)"
"$HERE/blame-resmgr" -f $OUT/trace.bqt &
RESMGR=$!
sleep 1
ls -l /dev/blame

echo "== recording the kernel trace for $((SECS + 2)) s (wide mode; no kernel-call, interrupt or system events)"
tracelogger -w -s $((SECS + 2)) -F1 -F2 -F7 -f $OUT/trace.kev >/dev/null 2>&1 &
TL=$!
sleep 1

echo "== running bq-demo with priority inheritance $PI for $SECS s"
"$HERE/bq-demo" all --pi "$PI" --seconds "$SECS" > $OUT/demo.log 2>&1
grep -E "MISSED|cycles" $OUT/demo.log | tail -5
CTRL=$(sed -n 's/^ctrl: pid \([0-9]*\).*/\1/p' $OUT/demo.log)
wait $TL

echo "== converting the trace"
"$HERE/bq-kev" $OUT/trace.kev >> $OUT/trace.bqt
sleep 1

echo "== blame why ctrl --last-miss   (ctrl is pid $CTRL)"
"$HERE/blame" why "$CTRL" --last-miss
echo "== blame stats ctrl"
"$HERE/blame" stats "$CTRL"
echo
echo "Recorded trace: $OUT/trace.kev (open it in the Momentics System Profiler to compare)"
echo "Converted trace: $OUT/trace.bqt (blame-replay works on it on any machine)"
kill $RESMGR 2>/dev/null
