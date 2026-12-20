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

# A handler (OP_PUSH_HANDLER) keeps its jmp_buf in the C frame of its dispatch
# loop, and entering a continuation from deeper in the C stack abandons those
# frames, so it is refused while a handler is installed. hot is native (forced; the first call only warms it)
# and calls cold, which the JIT refuses (it pushes a handler), so cold runs in a
# nested vm_run; the thunk captures and re-enters inside it, which needs the
# nested run's C frame to go.
cat > "$dir/nested.scm" <<'SCM'
(define k #f)
(define n 0)
(define armed #f)
(define (cold)
  (with-exception-handler (lambda (e) (display (error-object-message e)) (newline) 0)
    (lambda ()
      (call/cc-full (lambda (c) (set! k c)))
      (set! n (+ n 1))
      (if (and armed (< n 4)) (k 1))
      n)))
(define (hot) (+ 1 (cold)))
(hot)
(set! armed #t)
(set! n 0)
(display "llvm=") (display (guard (e (#t #f)) (curry-llvm-available?))) (newline)
(display (hot)) (newline)
SCM
got=$(CURRY_JIT=force "$curry" --clear-cache "$dir/nested.scm" 2>&1)
case $got in
    *"llvm=#t"*)
        case $got in
            *"while an exception handler is installed"*) ;;
            *) echo "FAIL: entering past a nested vm_run's handler was not refused: $got"; bad=1 ;;
        esac ;;
    *) [ "$(printf %s "$got" | tail -1)" = 5 ] || { echo "FAIL: without a JIT the same program gave: $got"; bad=1; } ;;
esac

# A call/cc that has not returned has an escape record (its jmp_buf is in a C frame).
# Entering a full continuation from deeper in the C stack abandons that frame, so the
# record must go with it: if it stayed, calling the escape continuation later would
# longjmp into a frame that no longer exists (found in the security review of step 4,
# which refused the entry; since call/cc is the full continuation, the entry is made
# and the record dropped). The global `g` is call/cc when the call is made and a
# closure when the capture is made, so the frame classifier takes the C frame for
# call plumbing. Entering must work, and calling `saved` afterwards must re-enter
# its copy instead of jumping.
cat > "$dir/stale.scm" <<'SCM'
(define g call/cc)
(define saved #f)
(define kk #f)
(define n 0)
(define (t)
  (g (lambda (esc)
       (set! saved esc)
       (set! g (lambda (x) x))
       (call/cc-full (lambda (k) (set! kk k)))
       (set! n (+ n 1))
       (if (= n 1) (kk 1))
       n)))
(define m 0)
(define r (t))
(set! m (+ m 1))
(if (< m 2) (saved 50))
(display (list m r n)) (newline)
SCM
got=$("$curry" --clear-cache "$dir/stale.scm" 2>&1)
[ "$got" = "(1 50 2)" ] || { echo "FAIL: entering with a live call/cc, then calling its continuation, gave: $got"; bad=1; }

rm -rf "$dir"
[ $bad = 0 ] && echo "full continuations handlers test passed"
exit $bad
