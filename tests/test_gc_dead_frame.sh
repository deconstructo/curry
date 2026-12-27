#!/bin/bash
# Runs gc_dead_frame_tests.scm (#961) in up to 12 separate processes, and
# passes as soon as one run passes.
#
# The C stack is scanned conservatively, and a stray word on it sometimes
# points into the test's 24 MB vector and keeps it alive. Where that word
# falls changes from run to run (address-space layout randomisation): with
# the fix, a run fails at random, up to one time in three in a Debug build
# on macOS. Without the fix, the VM stack slot keeps the vector every time,
# and every run fails (30 out of 30 in Debug and in Release). So one
# passing run shows the fix works, and a real regression still fails all
# 12 runs. Usage: test_gc_dead_frame.sh <curry> <tests dir>
CURRY="$1"
DIR="$2"
for i in 1 2 3 4 5 6 7 8 9 10 11 12; do
    out="$("$CURRY" --clear-cache "$DIR/gc_dead_frame_tests.scm" 2>&1)" && {
        echo "$out"
        echo "passed on run $i"
        exit 0
    }
    echo "run $i: $out"
done
echo "FAIL: the vector was kept in all 12 runs"
exit 1
