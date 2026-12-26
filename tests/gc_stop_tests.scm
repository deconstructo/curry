;;; gc_stop_tests.scm -- stopping threads for a collection
;;;
;;; Curry's own collector (CURRY_GC=own) stops each thread at a safe point,
;;; scans a parked thread (one in a blocking call) without waiting for it,
;;; and suspends a thread that does neither within about 1 ms
;;; (docs/thoughts/own-collector-design-2026-12-26.md, section 5). This file
;;; makes collections while other actors are in each of those states:
;;;   - a loop that never allocates (stops at the VM's safe points),
;;;   - a thread waiting on a semaphore (parked),
;;;   - a long GMP computation, in C, with no safe point (suspended),
;;; and checks that nothing hangs and that every result and every live value
;;; survives. Under Boehm the same checks hold, which is also worth testing.

(import (scheme base) (scheme write) (curry sync))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define done (make-semaphore 0))
(define gate (make-semaphore 0))

;; 1. A loop without allocation: fixnum arithmetic only.
(define loop-result #f)
(spawn (lambda ()
         (let lp ((i 0) (acc 0))
           (if (= i 20000000)
               (set! loop-result acc)
               (lp (+ i 1) (if (> acc 1000000) (- acc 999983) (+ acc i)))))
         (sem-post! done)))

;; 2. Parked: waits until the main thread opens the gate, holding a list
;; that only its own stack keeps alive.
(define parked-result #f)
(spawn (lambda ()
         (let ((mine (let lp ((i 0) (acc '())) (if (= i 1000) acc (lp (+ i 1) (cons (* i 1.0) acc))))))
           (sem-wait! gate)
           (set! parked-result (apply + mine)))
         (sem-post! done)))

;; 3. Long C: a big power in GMP. integer-length of 3^n is floor(n log2 3) + 1.
(define gmp-result #f)
(spawn (lambda ()
         (set! gmp-result (integer-length (expt 3 20000000)))
         (sem-post! done)))

;; Meanwhile: allocate, keep some of it, and collect, many times.
(define kept
  (let lp ((round 0) (acc '()))
    (if (= round 40)
        acc
        (begin
          (gc)
          (lp (+ round 1)
              (cons (let build ((i 0) (l '())) (if (= i 2000) l (build (+ i 1) (cons (vector i (* i 0.5)) l))))
                    acc))))))

(sem-post! gate)
(sem-wait! done) (sem-wait! done) (sem-wait! done)
(gc)

(check "values kept by the main thread" (map length kept) (make-list 40 2000))
(check "a kept vector" (vector-ref (car (car kept)) 1) 999.5)
(check "the loop without allocation" loop-result
       (let lp ((i 0) (acc 0))
         (if (= i 20000000) acc (lp (+ i 1) (if (> acc 1000000) (- acc 999983) (+ acc i))))))
(check "the parked thread's own list" parked-result 499500.0)
(check "the long GMP computation" gmp-result 31699251)

(newline)
(display "gc_stop: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
