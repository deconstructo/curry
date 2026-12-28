;;; gc_dead_frame_tests.scm -- a returned call's data is not kept (#961)
;;;
;;; The collector scans each VM stack up to sp, plus 16 slots of slack for
;;; a thread stopped by a signal in the middle of a push. Those 16 slots
;;; just above sp hold what the last returned call left there, so when the
;;; collecting thread's own stack was scanned with the slack, a call that
;;; built a large structure at the top level kept it alive until something
;;; deeper overwrote the slots, and every later collection marked it again
;;; (bignum-factorial in tests/bench_wide.scm ran 5 times slower after
;;; list-ops). The collecting thread now gets no slack (src/vm.c,
;;; vm_push_roots).
;;;
;;; One 24 MB vector, which holds no pointers, so nothing else is kept with
;;; it. The interpreter's C locals for a primitive call keep the last result
;;; they saw, and C stacks are scanned conservatively; in an unoptimised
;;; build that alone would keep a large result alive. small-call makes a
;;; tiny vector through the same path, which overwrites those locals, from a
;;; frame with fewer slots, which leaves the VM stack slots above it as
;;; big-call left them. (A test with lists was kept alive by other C stack
;;; slots under GCC -O0.) Before the change: 23 MB kept, on macOS and Linux,
;;; Release and Debug; after: none.
;;;
;;; A stray word on the C stack can still point into the vector in some runs,
;;; so ctest runs this file through test_gc_dead_frame.sh, which passes when
;;; one of several runs does.

(import (scheme base) (scheme write))

(define (in-use)
  (gc)
  (let ((s (gc-stats)))
    (- (cdr (assq 'heap-size s)) (cdr (assq 'free-bytes s)))))

(define (big-call) (let ((v (make-vector 3000000 0)) (w (make-vector 10 1))) (vector-length v)))
(define (small-call) (vector-length (make-vector 1 0)))

(define before (in-use))
(big-call)
(small-call)
(define kept (- (in-use) before))
(display "kept ") (display (quotient kept 1024)) (display " KB") (newline)
(unless (< kept (* 2 1024 1024))
  (display "FAIL: a returned call's vector is not kept") (newline)
  (exit 1))
