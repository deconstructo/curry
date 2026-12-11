#!/bin/sh
# A continuation call that leaves dynamic-wind after thunks unrun for lack of
# C stack must say so, as a raise does (#598, see after_thunk_overflow_test.sh).
# It used to deliver the continuation's value as if every thunk had run.
#
# Each after thunk calls the continuation again, so each unwind starts inside
# the one before and the stack grows once per frame. `count` is how many thunks
# ran: a result other than stack-overflow with fewer than 3000 is the bug.
# The padding sweep moves the stack limit over every position among the thunks.
# Usage: continuation_after_thunk_overflow_test.sh <curry>
curry=$1
dir=$(mktemp -d) || exit 1
cat > "$dir/p.scm" <<'SCM'
(import (scheme base) (scheme write))
(define count 0)
(define (nest n k)
  (dynamic-wind (lambda () #f)
                (lambda () (if (= n 0) (k 'done) (nest (- n 1) k)))
                (lambda () (set! count (+ count 1)) (k 'again))))
(define r (guard (e (#t (if (error-object? e) (error-object-code e) e)))
            (call/cc (lambda (k) (nest 3000 k)))))
(write (if (or (eq? r 'stack-overflow) (= count 3000)) 'ok (list r count)))
SCM
ulimit -s 8192 2>/dev/null

chunk=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
chunk=$chunk$chunk$chunk                       # 192 bytes
pad=
i=0
bad=0
while [ $i -lt 256 ]; do                        # 48 KB in all
    got=$(STACK_PAD=$pad "$curry" --clear-cache "$dir/p.scm" 2>&1)
    if [ "$got" != ok ]; then
        echo "FAIL: with $((i * 192)) bytes of padding got $got"
        bad=1
        break
    fi
    pad=$pad$chunk
    i=$((i + 1))
done
rm -rf "$dir"
[ $bad = 0 ] && echo "continuation after thunk overflow test passed"
exit $bad
