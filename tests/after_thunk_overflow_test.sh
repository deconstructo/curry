#!/bin/sh
# When raising dynamic-wind after thunks use up the C stack, the handler gets
# stack-overflow wherever the limit happens to fall (#597). It used to get the
# thunk's own value whenever the last thunk that ran only just fitted.
#
# The environment sits at the top of the main thread's stack, so padding it
# moves every frame down. Stepping the padding over more than one thunk's
# worth of stack, in steps narrower than the window that failed, tries every
# position of the limit.
# Usage: after_thunk_overflow_test.sh <curry>
curry=$1
dir=$(mktemp -d) || exit 1
cat > "$dir/p.scm" <<'SCM'
(import (scheme base) (scheme write))
(define (raising-afters n)
  (dynamic-wind (lambda () #f)
                (lambda () (if (= n 0) (raise 1) (raising-afters (- n 1))))
                (lambda () (raise 2))))
(write (guard (e (#t (if (error-object? e) (error-object-code e) e)))
         (raising-afters 3000)))
SCM
ulimit -s 8192 2>/dev/null

chunk=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
chunk=$chunk$chunk$chunk                       # 192 bytes
pad=
i=0
bad=0
while [ $i -lt 256 ]; do                        # 48 KB in all
    got=$(STACK_PAD=$pad "$curry" --clear-cache "$dir/p.scm" 2>&1)
    if [ "$got" != stack-overflow ]; then
        echo "FAIL: with $((i * 192)) bytes of padding got $got"
        bad=1
        break
    fi
    pad=$pad$chunk
    i=$((i + 1))
done
rm -rf "$dir"
[ $bad = 0 ] && echo "after thunk overflow test passed"
exit $bad
