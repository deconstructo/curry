;;; gc_dead_frame_tests.scm -- a returned call's data is not kept (#961)
;;;
;;; The collector scans each VM stack up to sp, plus 16 slots of slack for
;;; a thread stopped by a signal in the middle of a push. Those 16 slots
;;; just above sp hold what the last returned call left there, so when the
;;; collecting thread's own stack was scanned with the slack, a call that
;;; built about 35 MB of lists at the top level kept all of it alive until
;;; something deeper overwrote the slots, and every later collection
;;; marked it again (bignum-factorial in tests/bench_wide.scm ran 5 times
;;; slower after list-ops). The collecting thread now gets no slack
;;; (src/vm.c, vm_push_roots).

(import (scheme base) (scheme write))

(define fail 0)
(define (check label ok)
  (unless ok (display "FAIL: ") (display label) (newline) (set! fail (+ fail 1))))

(define (in-use)
  (gc)
  (let ((s (gc-stats)))
    (- (cdr (assq 'heap-size s)) (cdr (assq 'free-bytes s)))))

(define (iota* n) (let lp ((i (- n 1)) (acc '())) (if (< i 0) acc (lp (- i 1) (cons i acc)))))
(define (list-ops n)
  (let ((l (iota* n)))
    (length (reverse (append l (map (lambda (x) (* x x)) l))))))

;; The same primitives on tiny lists, through a frame with fewer slots: in
;; an unoptimised build the interpreter's C locals for a primitive call keep
;; the last result they saw, and the collector scans C stacks
;; conservatively; this overwrites them, and leaves the VM stack slots above
;; this call's frame as list-ops left them.
(define (small-ops) (length (reverse (append (list 1) (map (lambda (x) x) (list 2))))))

(define before (in-use))
(list-ops 600000)   ; about 2.4 million pairs, over 70 MB
(small-ops)
(define after (in-use))
(check "a returned call's lists are not kept"
       (< (- after before) (* 2 1024 1024)))
(display "in use before ") (display (quotient before 1024))
(display " KB, after ") (display (quotient after 1024)) (display " KB") (newline)
(if (> fail 0) (exit 1))
