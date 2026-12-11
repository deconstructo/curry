#!/usr/bin/env bash
# curry under a limit on its address space (ulimit -v) (#626).
#
# Every thread's VM used to reserve about 120 MB, and the work pool starts a
# worker per core, so a 2 GB limit left the collector no room for its heap:
# allocation returned NULL and curry crashed with no message, now and then,
# depending on how the threads happened to start. A limited run must start
# every time, and an allocation that cannot be met must stop curry with a
# message and a plain exit status, not a signal.
#
# Linux only: macOS does not enforce the limit.
CURRY="${1:?usage: test_address_space_limit.sh <curry>}"
[ "$(uname -s)" = Linux ] || { echo "skipped: ulimit -v is not enforced here"; exit 0; }

dir="$(mktemp -d)"; trap 'rm -rf "$dir"' EXIT
pass=0; fail=0
ok()  { pass=$((pass + 1)); }
bad() { fail=$((fail + 1)); echo "FAIL: $1"; }

echo '(display "up")' > "$dir/ok.scm"
failed=0
for i in $(seq 1 100); do
    out="$( ( ulimit -v 2000000; "$CURRY" "$dir/ok.scm" 2>&1 ) )"
    [ "$out" = "up" ] || { failed=$((failed + 1)); last="$out"; }
done
[ "$failed" -eq 0 ] && ok || bad "$failed of 100 limited starts failed (last output: $last)"

# 3.2 GB of vector cannot fit in 2 GB. Whatever the language does about it, the
# process must end by itself with a status below 128 (not killed by a signal).
echo '(define v (make-vector 400000000 0)) (vector-set! v 399999999 1) (display "survived")' > "$dir/big.scm"
( ulimit -v 2000000; "$CURRY" "$dir/big.scm" >"$dir/big.out" 2>&1 )
rc=$?
[ "$rc" -lt 128 ] && ok || bad "a 3.2 GB vector under a 2 GB limit ended with status $rc"
grep -q survived "$dir/big.out" && bad "the vector was allocated under the limit" || ok

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
