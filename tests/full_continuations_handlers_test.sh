#!/bin/sh
# call/cc-full and exception handlers (found in the security review of #821).
#
# A full continuation restores frames, but a handler record (frame index, catch
# offset) and the jmp_buf it jumps to belong to the vm_run activation that
# pushed it. Entering a continuation under another activation's handler, even
# at the same handler depth, let a later raise jump to that offset in whatever
# function the restored frame held ("apply: not a procedure" in the first
# version). It must be refused; entering under the same handler must work.
#
# The refusal cannot be caught in-process: guard, call/cc and eval all add a C
# frame, and that is refused first for a different reason. So this runs two
# scripts and reads what they print.
# Usage: full_continuations_handlers_test.sh <curry>
curry=$1
# CURRY_JIT=force compiles every function to native code, and a native frame
# under a capture is not supported yet (see the design note): skip there, as
# full_continuations_tests.scm does.
if [ "$CURRY_JIT" = force ]; then echo "skipped: native frames are not supported yet"; exit 0; fi
dir=$(mktemp -d) || exit 1
bad=0

cat > "$dir/refused.scm" <<'SCM'
(define k #f)
(define n 0)
(define (a x y z)
  (with-exception-handler (lambda (e) 42)
    (lambda ()
      (call/cc-full (lambda (c) (set! k c)))
      (if (> n 0) (car 5))
      'a-done)))
(display (a 1 2 3)) (newline)
(define (b)
  (with-exception-handler (lambda (e) (display (error-object-message e)) (newline) 7)
    (lambda () (set! n (+ n 1)) (k 1))))
(display (b)) (newline)
(display "survived") (newline)
SCM
got=$("$curry" --clear-cache "$dir/refused.scm" 2>&1)
case $got in
    *"different exception handler"*) ;;
    *) echo "FAIL: entering under another form's handler was not refused: $got"; bad=1 ;;
esac
case $got in
    *survived*) echo "FAIL: the script went on after the refusal"; bad=1 ;;
esac

cat > "$dir/same.scm" <<'SCM'
(define (t)
  (let ((n 0))
    (with-exception-handler (lambda (e) 0)
      (lambda ()
        (let ((k (call/cc-full (lambda (c) c))))
          (set! n (+ n 1))
          (if (< n 3) (k k))
          n)))))
(display (t)) (newline)
SCM
got=$("$curry" --clear-cache "$dir/same.scm" 2>&1)
[ "$got" = 3 ] || { echo "FAIL: re-entry under the same handler gave: $got"; bad=1; }

rm -rf "$dir"
[ $bad = 0 ] && echo "full continuations handlers test passed"
exit $bad
